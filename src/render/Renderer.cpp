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
#include "mc/client/renderer/chunks/RenderChunkGeometry.h"
#include "mc/client/renderer/chunks/RenderChunkInstanced.h"
#include "mc/client/renderer/game/LevelRenderer.h"
#include "mc/client/renderer/game/LevelRendererCamera.h"
#include "mc/client/renderer/game/LevelRendererPlayer.h"
#include "mc/client/renderer/texture/TextureUVCoordinateSet.h"
#include "mc/deps/minecraft_renderer/framebuilder/dragon/RenderMetadata.h"
#include "mc/deps/minecraft_renderer/renderer/MaterialPtr.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/ShulkerBoxBlockActor.h"
#include "mc/world/level/block/actor/component/IVanillaRenderBlockActorComponent.h"
#include "mc/world/level/block/states/BuiltInBlockStates.h"
#include "mc/world/level/chunk/LevelChunk.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bbbe::render {

namespace {

core::BakeRegistry gRegistry;
Config             gConfig;

std::atomic<bool> gBroken{false};      // the game's mesh data did not look as expected
std::atomic<bool> gPackMissing{false}; // our textures are not in the terrain atlas

// Main thread only, summed up over a second for /bbbe status.
struct Stats {
    unsigned     frames{}, ticks{};
    std::size_t  removed{}, drawn{};
    std::int64_t queueNs{}, filterNs{}, drawNs{}, tickNs{};
};
Stats           gStats, gLastSecond;
std::thread::id gMainThread;

int                                              gTicks{};
bool                                             gReportedGiveUp{};
std::optional<int>                               gDimension;
std::unordered_map<std::string, core::AtlasRect> gAtlas; // main thread

thread_local bool                       tMeshing = false; // this thread builds a chunk mesh
thread_local std::vector<core::PartPtr> tEmitted;         // what it put into that mesh
thread_local bool tAsked = false; // the first dispatcher overload already decided for the second one it calls

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

core::Pos toCore(BlockPos const& p) { return {p.x, p.y, p.z}; }

bool onMainThread() { return std::this_thread::get_id() == gMainThread; }

// Adds the lifetime of the object to one of the times, counting nested calls of the same kind once.
class Timer {
public:
    Timer(std::int64_t& total, int& depth) : mTotal(total), mDepth(depth), mStart(std::chrono::steady_clock::now()) {
        ++mDepth;
    }
    ~Timer() {
        if (--mDepth == 0)
            mTotal += std::chrono::nanoseconds(std::chrono::steady_clock::now() - mStart).count();
    }
    Timer(Timer const&)            = delete;
    Timer& operator=(Timer const&) = delete;

private:
    std::int64_t&                         mTotal;
    int&                                  mDepth;
    std::chrono::steady_clock::time_point mStart;
};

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

bool active() { return gConfig.enabled && !gBroken.load(std::memory_order_relaxed); }

// Chests, ender chests and shulker boxes all derive from ChestBlockActor.
ChestBlockActor* containerOf(IVanillaRenderBlockActorComponent& component) {
    auto const renderer = component.getRendererId();
    if (renderer != BlockActorRendererId::Chest && renderer != BlockActorRendererId::EnderChest
        && renderer != BlockActorRendererId::ShulkerBox)
        return nullptr;
    return &static_cast<ChestBlockActor&>(component.getBlockActor());
}

bool isAnimating(ChestBlockActor const& actor) {
    return gConfig.animations && (actor.mIsOpen || actor.mOpenness > 0 || actor.mOldOpenness > 0);
}

// The leading half draws a double chest; the other one draws nothing.
bool isTrailingHalf(ChestBlockActor const& actor) { return actor.mLargeChestPaired && !actor.mPairLead; }

bool visit(BlockSource& region, ChestBlockActor& actor, Block const& block) {
    return gRegistry.visit(
        {&actor, toCore(actor.mPosition.get()), &block, actor.mLargeChestPaired, isAnimating(actor)},
        nowMs(),
        [&] { return makeParts(region, actor, block); }
    );
}

// True if the terrain mesh shows the block entity, so its own draw must be skipped.
bool inMesh(BlockSource& region, IVanillaRenderBlockActorComponent& component, Block const& block) {
    if (!active()) return false;
    auto* const actor = containerOf(component);
    if (!actor || isTrailingHalf(*actor)) return false;
    if (visit(region, *actor, block)) return true;
    if (onMainThread()) ++gStats.drawn;
    return false;
}

// Takes containers that are at rest in the terrain mesh out of the camera's queues, which spares the game all the
// work it does for each of them before the dispatcher is even called.
void filterQueues(LevelRendererCamera& camera) {
    if (!active()) return;
    static int  depth = 0;
    Timer const timer(gStats.filterNs, depth);
    auto const  describe = [](auto const& component) -> std::optional<core::ActorState> {
        auto const* const actor = containerOf(*component);
        if (!actor) return std::nullopt;
        bool const animating = isAnimating(*actor);
        // The record of a double chest belongs to its leading half.
        if (isTrailingHalf(*actor))
            return core::ActorState{
                actor->mLargeChestPaired,
                toCore(actor->mLargeChestPairedPosition.get()),
                nullptr,
                actor,
                animating
            };
        return core::ActorState{actor, toCore(actor->mPosition.get()), nullptr, actor->mLargeChestPaired, animating};
    };
    auto const now = nowMs();
    for (auto* queue :
         {&camera.mRenderComponentRenderQueue.get(),
          &camera.mRenderComponentRenderAlphaQueue.get(),
          &camera.mRenderComponentShadowQueue.get()})
        gStats.removed += gRegistry.removeBaked(*queue, now, describe);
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

// ---- main thread: collecting block entities ----

int gQueueDepth = 0, gDrawDepth = 0, gTickDepth = 0;

LL_TYPE_INSTANCE_HOOK(
    QueueCameraHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::$queueRenderEntities,
    void,
    LevelRenderPreRenderUpdateParameters const& parameters
) {
    {
        Timer const timer(gStats.queueNs, gQueueDepth);
        origin(parameters);
    }
    filterQueues(*this);
}

LL_TYPE_INSTANCE_HOOK(
    QueuePlayerHook,
    ll::memory::HookPriority::Normal,
    LevelRendererPlayer,
    &LevelRendererPlayer::$queueRenderEntities,
    void,
    LevelRenderPreRenderUpdateParameters const& parameters
) {
    {
        Timer const timer(gStats.queueNs, gQueueDepth);
        origin(parameters);
    }
    filterQueues(*this);
}

LL_TYPE_INSTANCE_HOOK(
    DrawCameraHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::$renderBlockEntities,
    void,
    BaseActorRenderContext& context,
    bool                    alphaLayer
) {
    Timer const timer(gStats.drawNs, gDrawDepth);
    origin(context, alphaLayer);
}

LL_TYPE_INSTANCE_HOOK(
    DrawPlayerHook,
    ll::memory::HookPriority::Normal,
    LevelRendererPlayer,
    &LevelRendererPlayer::$renderBlockEntities,
    void,
    BaseActorRenderContext& context,
    bool                    alphaLayer
) {
    Timer const timer(gStats.drawNs, gDrawDepth);
    origin(context, alphaLayer);
}

LL_TYPE_INSTANCE_HOOK(
    FrameHook,
    ll::memory::HookPriority::Normal,
    LevelRenderer,
    &LevelRenderer::renderLevel,
    void,
    ScreenContext&           screen,
    FrameRenderObject const& frame
) {
    origin(screen, frame);
    ++gStats.frames;
    // Containers that open or close should not have to wait for the next tick.
    requestRebuilds(0);
}

// Only measured: a world ticks its block entities whether they are drawn or not.
LL_TYPE_INSTANCE_HOOK(
    TickBlockActorsHook,
    ll::memory::HookPriority::Normal,
    LevelChunk,
    &LevelChunk::tickBlockEntities,
    void,
    BlockSource& region
) {
    if (!onMainThread()) return origin(region);
    Timer const timer(gStats.tickNs, gTickDepth);
    origin(region);
}

// The game rebuilds the terrain as soon as a second chest is placed. Knowing about the pair by then saves a rebuild.
LL_TYPE_INSTANCE_HOOK(
    PairChestsHook,
    ll::memory::HookPriority::Normal,
    ChestBlockActor,
    &ChestBlockActor::_pairWith,
    void,
    ChestBlockActor* other,
    BlockSource&     region,
    bool             isLead
) {
    origin(other, region, isLead);
    if (!onMainThread() || !active() || !region.getLevel().isClientSide()) return;
    if (!mLargeChestPaired || isTrailingHalf(*this)) return;
    BlockPos const& pos = mPosition.get();
    if (region.getBlockEntity(pos) != static_cast<BlockActor*>(this)) return;
    visit(region, *this, region.getBlock(pos));
}

// A camera switches to the newest mesh of a sub-chunk.
LL_TYPE_INSTANCE_HOOK(
    PromoteMeshHook,
    ll::memory::HookPriority::Normal,
    RenderChunkInstanced,
    &RenderChunkInstanced::promoteSortedGeometry,
    void
) {
    auto const* const before = mCurrentRenderChunkGeometry.get();
    origin();
    auto const* const after = mCurrentRenderChunkGeometry.get();
    if (after && after != before) gRegistry.shown(core::subChunkOf(toCore(after->mPosition.get())), after);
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
    if (forExport) return origin(geometry, transparentLeaves, lightingType, forExport, lighting);
    tEmitted.clear();
    tMeshing = true;
    origin(geometry, transparentLeaves, lightingType, forExport, lighting);
    tMeshing = false;
    gRegistry.built(core::subChunkOf(toCore(geometry.mPosition.get())), &geometry, std::exchange(tEmitted, {}));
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
    if (!tMeshing || !gRegistry.mayContain(&block)) return origin(tessellator, block, pos, useCalcWithCache);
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
    tEmitted.push_back(part);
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

// The hooks that hide block entities go last: nothing is hidden unless the rest is in place.
using AllHooks = HookSet<
    BuildChunkHook,
    TessellateHook,
    ReloadBlockTexturesHook,
    InitBlocksHook,
    PromoteMeshHook,
    PairChestsHook,
    FrameHook,
    TickBlockActorsHook,
    DrawCameraHook,
    DrawPlayerHook,
    RenderBlockActorHook,
    RenderBlockActorAtHook,
    QueueCameraHook,
    QueuePlayerHook>;

} // namespace

bool install() { return AllHooks::install(); }

void uninstall() {
    gRegistry.releaseAll();
    requestRebuilds(std::numeric_limits<std::size_t>::max());
    AllHooks::uninstall();
    gRegistry.clear();
}

void configure(Config const& config) {
    gConfig = config;
    gRegistry.releaseAll();
}

void tick() {
    gMainThread = std::this_thread::get_id();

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

    ++gStats.ticks;
    if (++gTicks % 20 == 0) gLastSecond = std::exchange(gStats, {});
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
    auto const frames   = std::max(gLastSecond.frames, 1u);
    auto const perFrame = [&](std::int64_t ns) { return static_cast<double>(ns) / 1e6 / frames; };
    return std::format(
        "Better Bedrock Block Entities: {}\n"
        "Seen: {}, baked: {}, not supported: {}, gave up: {}, rebuilds waiting: {}\n"
        "Per frame: {} left out, {} drawn the vanilla way\n"
        "Milliseconds per frame: collecting {:.2f}, filtering {:.2f}, drawing {:.2f}, ticking {:.2f}",
        state,
        counts.tracked,
        counts.baked,
        counts.unsupported,
        counts.givenUp,
        counts.pendingRebuilds,
        gLastSecond.removed / frames,
        gLastSecond.drawn / frames,
        perFrame(gLastSecond.queueNs),
        perFrame(gLastSecond.filterNs),
        perFrame(gLastSecond.drawNs),
        perFrame(gLastSecond.tickNs)
    );
}

} // namespace bbbe::render
