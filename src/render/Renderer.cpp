#include "render/Renderer.h"

#include "core/BakeRegistry.h"
#include "mod/BetterBlockEntities.h"
#include "render/Emitter.h"

#include "ll/api/io/Logger.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/blockactor/BlockActorRenderDispatcher.h"
#include "mc/client/renderer/chunks/RenderChunkBuilder.h"
#include "mc/client/renderer/chunks/RenderChunkCoordinator.h"
#include "mc/client/renderer/game/LevelRenderer.h"
#include "mc/client/renderer/texture/TextureUVCoordinateSet.h"
#include "mc/deps/minecraft_renderer/framebuilder/dragon/RenderMetadata.h"
#include "mc/deps/minecraft_renderer/renderer/MaterialPtr.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/ShulkerBoxBlockActor.h"
#include "mc/world/level/block/actor/component/IVanillaRenderBlockActorComponent.h"
#include "mc/world/level/block/states/BuiltInBlockStates.h"

#include <atomic>
#include <chrono>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace bbbe::render {

namespace {

core::BakeRegistry gRegistry;
Config             gConfig;

std::atomic<bool> gBroken{false};      // the game's mesh data did not look as expected
std::atomic<bool> gPackMissing{false}; // our textures are not in the terrain atlas

std::atomic<unsigned> gHidden{0}, gDrawn{0}; // since the last tick that sampled them
unsigned              gHiddenPerSecond{}, gDrawnPerSecond{};

int                                              gTicks{};
bool                                             gReportedGiveUp{};
std::optional<int>                               gDimension;
std::unordered_map<std::string, core::AtlasRect> gAtlas; // main thread

thread_local int  tMeshing = 0;     // nonzero while this thread builds a chunk mesh
thread_local bool tAsked   = false; // the first dispatcher overload already decided for the second one it calls

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

core::Pos toCore(BlockPos const& p) { return {p.x, p.y, p.z}; }

struct Texture {
    core::ModelKind kind{};
    std::string     name; // key in our terrain_texture.json
};

std::optional<Texture> textureOf(std::string_view block, bool large) {
    using enum core::ModelKind;
    constexpr std::string_view Prefix = "minecraft:";
    if (!block.starts_with(Prefix)) return std::nullopt;
    block.remove_prefix(Prefix.size());

    if (block.ends_with("shulker_box")) {
        if (!gConfig.shulkerBoxes) return std::nullopt;
        if (block == "undyed_shulker_box") return Texture{ShulkerBox, "bbbe_shulker_undyed"};
        auto const suffix = block.find("_shulker_box");
        if (suffix == std::string_view::npos) return std::nullopt;
        auto color = block.substr(0, suffix);
        if (color == "light_gray") color = "silver";
        return Texture{ShulkerBox, "bbbe_shulker_" + std::string{color}};
    }
    if (block == "ender_chest") {
        if (!gConfig.enderChests) return std::nullopt;
        return Texture{SingleChest, "bbbe_ender_chest"};
    }
    if (!gConfig.chests) return std::nullopt;

    std::string name;
    if (block == "chest" || block == "trapped_chest") {
        name = "bbbe_" + std::string{block};
    } else if (block.ends_with("copper_chest")) {
        std::string_view stage = "default";
        for (std::string_view const s : {"exposed", "weathered", "oxidized"})
            if (block.find(s) != std::string_view::npos) stage = s;
        name = "bbbe_copper_chest_" + std::string{stage};
    } else {
        return std::nullopt;
    }
    return large ? Texture{DoubleChest, name + "_double"} : Texture{SingleChest, name};
}

std::optional<core::AtlasRect> atlasRect(std::string const& name) {
    if (auto const it = gAtlas.find(name); it != gAtlas.end()) return it->second;
    auto const uv = BlockGraphics::getTextureUVCoordinateSet(name, 0, 0);
    // An unknown name yields the "missing" tile, which would paint every chest magenta.
    if (uv.sourceFileLocation->mPath->value.find("textures/entity/") == std::string::npos) {
        if (!gPackMissing.exchange(true))
            logger().error(
                "Texture '{}' is not in the terrain atlas (got '{}'). Is resource_packs/ next to the mod's dll?",
                name,
                uv.sourceFileLocation->mPath->value
            );
        return std::nullopt;
    }
    core::AtlasRect const rect{uv._u0, uv._v0, uv._u1, uv._v1, uv.mPBRTextureDataHandle};
    gAtlas.emplace(name, rect);
    return rect;
}

// Shulker boxes need their cut-outs; chests only need any layer the mesher draws with the terrain atlas.
void ensureRenderLayer(Block const& block, core::ModelKind kind) {
    using enum BlockRenderLayer;
    auto* graphics = const_cast<BlockGraphics*>(BlockGraphics::getForBlock(block));
    if (!graphics) return;
    BlockRenderLayer const layer = graphics->mRenderLayer;
    bool const cutout = layer == RenderlayerAlphatest || layer == RenderlayerAlphatestSingleSide;
    if (cutout || (kind != core::ModelKind::ShulkerBox && layer == RenderlayerOpaque)) return;
    logger().debug("{}: render layer {} -> alphatest", block.getTypeName(), static_cast<int>(layer));
    graphics->mRenderLayer = RenderlayerAlphatestSingleSide;
}

core::PartPtr makePart(Block const& block, core::Pos const& pos, core::Shape const& shape, core::AtlasRect const& atlas) {
    auto part   = std::make_shared<core::Part>();
    part->pos   = pos;
    part->block = &block;
    part->shape = shape;
    part->atlas = atlas;
    return part;
}

std::vector<core::PartPtr> makeParts(BlockSource& region, ChestBlockActor& actor, Block const& block) {
    BlockPos const& pos = actor.mPosition.get();
    // Item icons, held items and moving blocks use actors that are not in the world.
    if (region.getBlockEntity(pos) != static_cast<BlockActor*>(&actor)) return {};

    bool const large   = actor.mLargeChestPaired != nullptr;
    auto const texture = textureOf(block.getTypeName(), large);
    if (!texture) return {};
    auto const atlas = atlasRect(texture->name);
    if (!atlas) return {};
    ensureRenderLayer(block, texture->kind);

    if (texture->kind == core::ModelKind::ShulkerBox) {
        int const facing = static_cast<ShulkerBoxBlockActor&>(actor).mFacing;
        if (facing > 5) return {};
        return {makePart(block, toCore(pos), {texture->kind, 0, core::shulkerRotation(static_cast<core::Face>(facing))}, *atlas)};
    }

    auto const direction = block.getState<Direction::Type>(BuiltInBlockStates::CardinalDirection());
    if (!direction || static_cast<int>(*direction) < 0 || static_cast<int>(*direction) > 3) return {};
    auto const facing   = static_cast<core::Horizontal>(static_cast<int>(*direction));
    auto const rotation = core::chestRotation(facing);
    if (!large) return {makePart(block, toCore(pos), {texture->kind, 0, rotation}, *atlas)};

    BlockPos const& otherPos = actor.mLargeChestPairedPosition.get();
    auto const      half     = core::halfOf(toCore(pos), toCore(otherPos), facing);
    if (!half) return {};
    return {
        makePart(block, toCore(pos), {texture->kind, *half, rotation}, *atlas),
        makePart(region.getBlock(otherPos), toCore(otherPos), {texture->kind, 1 - *half, rotation}, *atlas)
    };
}

// True if the block entity is in the terrain mesh, so its own draw can be skipped.
bool inMesh(BlockSource& region, IVanillaRenderBlockActorComponent& component, Block const& block) {
    if (!gConfig.enabled || gBroken.load(std::memory_order_relaxed)) return false;
    auto const renderer = component.getRendererId();
    if (renderer != BlockActorRendererId::Chest && renderer != BlockActorRendererId::EnderChest
        && renderer != BlockActorRendererId::ShulkerBox)
        return false;
    auto& actor = static_cast<ChestBlockActor&>(component.getBlockActor());
    // The leading half draws a double chest; the other one draws nothing.
    if (actor.mLargeChestPaired && !actor.mPairLead) return false;

    bool const moving = actor.mIsOpen || actor.mOpenness > 0 || actor.mOldOpenness > 0;
    bool const hidden = gRegistry.visit(
        {&actor, toCore(actor.mPosition.get()), &block, actor.mLargeChestPaired, moving && gConfig.animations},
        nowMs(),
        [&] { return makeParts(region, actor, block); }
    );
    (hidden ? gHidden : gDrawn).fetch_add(1, std::memory_order_relaxed);
    return hidden;
}

void requestRebuilds(std::size_t limit) {
    auto  client   = ll::service::getClientInstance();
    auto* player   = client ? client->getLocalPlayer() : nullptr;
    auto* renderer = client ? client->getLevelRenderer() : nullptr;
    if (!player || !renderer) return;
    auto const coordinator = renderer->getRenderChunkCoordinator(player->getDimensionId());
    if (!coordinator) return;
    for (auto const& [chunk, urgent] : gRegistry.takeRebuilds(limit)) {
        // The middle of the sub-chunk, so that its neighbours are left alone.
        BlockPos const inside{chunk.x * 16 + 8, chunk.y * 16 + 8, chunk.z * 16 + 8};
        coordinator->_setDirty(inside, inside, urgent, false, false);
    }
}

// ---- main thread: drawing block entities ----

LL_TYPE_INSTANCE_HOOK(
    RenderBlockActorHook,
    ll::memory::HookPriority::Normal,
    BlockActorRenderDispatcher,
    static_cast<void (BlockActorRenderDispatcher::*)(
        BaseActorRenderContext&,
        BlockSource&,
        IVanillaRenderBlockActorComponent&,
        Block const&,
        bool,
        mce::MaterialPtr const&,
        mce::ClientTexture const*,
        int,
        std::optional<dragon::RenderMetadata>
    )>(&BlockActorRenderDispatcher::render),
    void,
    BaseActorRenderContext&               context,
    BlockSource&                          region,
    IVanillaRenderBlockActorComponent&    component,
    Block const&                          block,
    bool                                  alphaLayer,
    mce::MaterialPtr const&               forcedMaterial,
    mce::ClientTexture const*             forcedTexture,
    int                                   breakingAmount,
    std::optional<dragon::RenderMetadata> metadata
) {
    // Breaking cracks are drawn over the block with a texture of their own.
    if (!alphaLayer && !forcedTexture && breakingAmount <= 0 && inMesh(region, component, block)) return;
    bool const outer = std::exchange(tAsked, true);
    origin(
        context,
        region,
        component,
        block,
        alphaLayer,
        forcedMaterial,
        forcedTexture,
        breakingAmount,
        std::move(metadata)
    );
    tAsked = outer;
}

LL_TYPE_INSTANCE_HOOK(
    RenderBlockActorAtHook,
    ll::memory::HookPriority::Normal,
    BlockActorRenderDispatcher,
    static_cast<void (BlockActorRenderDispatcher::*)(
        BaseActorRenderContext&,
        BlockSource&,
        IVanillaRenderBlockActorComponent&,
        Block const&,
        Vec3 const&,
        BlockPos const&,
        bool,
        mce::MaterialPtr const&,
        mce::ClientTexture const*,
        int,
        std::optional<dragon::RenderMetadata>
    )>(&BlockActorRenderDispatcher::render),
    void,
    BaseActorRenderContext&               context,
    BlockSource&                          region,
    IVanillaRenderBlockActorComponent&    component,
    Block const&                          block,
    Vec3 const&                           renderPos,
    BlockPos const&                       worldPos,
    bool                                  alphaLayer,
    mce::MaterialPtr const&               forcedMaterial,
    mce::ClientTexture const*             forcedTexture,
    int                                   breakingAmount,
    std::optional<dragon::RenderMetadata> metadata
) {
    if (!tAsked && !alphaLayer && !forcedTexture && breakingAmount <= 0 && inMesh(region, component, block)) return;
    origin(
        context,
        region,
        component,
        block,
        renderPos,
        worldPos,
        alphaLayer,
        forcedMaterial,
        forcedTexture,
        breakingAmount,
        std::move(metadata)
    );
}

// ---- mesher threads: building chunk meshes ----

LL_TYPE_INSTANCE_HOOK(
    BuildChunkHook,
    ll::memory::HookPriority::Normal,
    RenderChunkBuilder,
    &RenderChunkBuilder::build,
    void,
    RenderChunkGeometry&                                     geometry,
    bool                                                     transparentLeaves,
    BakedBlockLightType                                      lightingType,
    bool                                                     forExport,
    mce::framebuilder::FrameLightingModelCapabilities const& lighting
) {
    int const step = forExport ? 0 : 1;
    tMeshing += step;
    origin(geometry, transparentLeaves, lightingType, forExport, lighting);
    tMeshing -= step;
}

LL_TYPE_INSTANCE_HOOK(
    TessellateHook,
    ll::memory::HookPriority::Normal,
    BlockTessellator,
    &BlockTessellator::tessellateInWorld,
    bool,
    Tessellator&    tessellator,
    Block const&    block,
    BlockPos const& pos,
    bool            useCalcWithCache
) {
    if (tMeshing == 0 || !gRegistry.mayContain(&block)) return origin(tessellator, block, pos, useCalcWithCache);
    auto const part = gRegistry.find(toCore(pos), &block);
    if (!part) return origin(tessellator, block, pos, useCalcWithCache);
    if (!part->wanted.load() || gBroken.load(std::memory_order_relaxed)) {
        part->bakedAt.store(0);
        return origin(tessellator, block, pos, useCalcWithCache);
    }
    if (!emitPart(*this, tessellator, block, pos, *part)) {
        gBroken.store(true);
        return true;
    }
    std::int64_t notBaked = 0;
    part->bakedAt.compare_exchange_strong(notBaked, nowMs());
    return true;
}

// ---- the terrain atlas was rebuilt: every texture may have moved ----

void onAtlasChanged() {
    gAtlas.clear();
    gPackMissing.store(false);
    gRegistry.releaseAll();
}

LL_TYPE_STATIC_HOOK(
    ReloadBlockTexturesHook,
    ll::memory::HookPriority::Normal,
    BlockGraphics,
    &BlockGraphics::reloadBlockTextures,
    void,
    ResourcePackManager& packs,
    Experiments const&   experiments
) {
    origin(packs, experiments);
    onAtlasChanged();
}

LL_TYPE_STATIC_HOOK(
    InitBlocksHook,
    ll::memory::HookPriority::Normal,
    BlockGraphics,
    &BlockGraphics::initBlocks,
    void,
    ResourcePackManager& packs,
    Experiments const&   experiments
) {
    origin(packs, experiments);
    onAtlasChanged();
}

template <class... Hooks>
struct HookSet {
    static bool install() {
        bool const ok = ((Hooks::hook() == 0) && ...);
        if (!ok) uninstall();
        return ok;
    }
    static void uninstall() { (Hooks::unhook(), ...); }
};

// The hook that hides block entities goes last: nothing is hidden unless the rest is in place.
using AllHooks = HookSet<
    BuildChunkHook,
    TessellateHook,
    ReloadBlockTexturesHook,
    InitBlocksHook,
    RenderBlockActorHook,
    RenderBlockActorAtHook>;

} // namespace

bool install() { return AllHooks::install(); }

void uninstall() {
    gRegistry.releaseAll();
    requestRebuilds(std::numeric_limits<std::size_t>::max());
    AllHooks::uninstall();
    gRegistry.clear();
}

void configure(Config const& config) {
    gConfig                      = config;
    gRegistry.settings.handoffMs = config.handoffMs;
    gRegistry.releaseAll();
}

void tick() {
    static bool reportedBroken = false;
    if (gBroken.load() && !reportedBroken) {
        reportedBroken = true;
        logger().error("Unexpected chunk mesh data; baking is off for this session and vanilla rendering is used");
        gRegistry.releaseAll();
    }

    auto  client = ll::service::getClientInstance();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    if (!player) return;
    int const dimension = player->getDimensionId().mValue;
    if (gDimension != dimension) {
        gDimension = dimension;
        gRegistry.clear();
    }

    requestRebuilds(static_cast<std::size_t>(gConfig.rebuildsPerTick));

    if (++gTicks % 20 == 0) {
        gHiddenPerSecond = gHidden.exchange(0);
        gDrawnPerSecond  = gDrawn.exchange(0);
    }
    if (gTicks % 200 == 0) {
        gRegistry.sweep(nowMs());
        if (!gReportedGiveUp && gRegistry.counts().givenUp > 0) {
            gReportedGiveUp = true;
            logger().warn("The game did not mesh some block entities when asked; they stay vanilla. See /bbbe status");
        }
    }
}

void reset() {
    gRegistry.clear();
    gDimension.reset();
}

std::string statusText() {
    auto const        counts = gRegistry.counts();
    std::string_view state  = "on";
    if (!gConfig.enabled) state = "off";
    else if (gBroken.load()) state = "stopped, unexpected mesh data (see log)";
    else if (gPackMissing.load()) state = "stopped, resource pack not loaded (see log)";
    return std::format(
        "Better Bedrock Block Entities: {}\n"
        "Seen: {}, baked: {}, not supported: {}, gave up: {}, rebuilds waiting: {}\n"
        "Draws in the last second: {} skipped, {} vanilla",
        state,
        counts.tracked,
        counts.baked,
        counts.unsupported,
        counts.givenUp,
        counts.pendingRebuilds,
        gHiddenPerSecond,
        gDrawnPerSecond
    );
}

} // namespace bbbe::render
