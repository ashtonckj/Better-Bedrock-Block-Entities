#include "render/Subject.h"

#include "mod/BetterBlockEntities.h"

#include "ll/api/io/Logger.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/model/geom/Cube.h"
#include "mc/client/model/geom/ModelPart.h"
#include "mc/client/model/models/BedModel.h"
#include "mc/client/model/models/BellModel.h"
#include "mc/client/model/models/DragonHeadModel.h"
#include "mc/client/model/models/PiglinHeadModel.h"
#include "mc/client/model/models/SkeletonHeadModel.h"
#include "mc/client/renderer/actor/ActorTextureInfo.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/blockactor/BedRenderer.h"
#include "mc/client/renderer/blockactor/BellBlockActorRenderer.h"
#include "mc/client/renderer/blockactor/BlockActorRenderDispatcher.h"
#include "mc/client/renderer/blockactor/SkullBlockRenderer.h"
#include "mc/client/renderer/game/LevelRenderer.h"
#include "mc/client/renderer/texture/TextureUVCoordinateSet.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/actor/BedBlockActor.h"
#include "mc/world/level/block/actor/BellBlockActor.h"
#include "mc/world/level/block/actor/ShulkerBoxBlockActor.h"
#include "mc/world/level/block/actor/SkullBlockActor.h"
#include "mc/world/level/block/states/BuiltInBlockStates.h"

#include <cmath>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace bbbe::render {

namespace {

using core::ModelKind;
using core::PartPtr;

Config                                           gConfig;
bool                                             gPackMissing{};
std::unordered_map<std::string, core::AtlasRect> gAtlas;

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

core::Pos toCore(BlockPos const& p) { return {p.x, p.y, p.z}; }

// ---- textures ----

std::optional<core::AtlasRect> atlasRect(std::string const& name) {
    if (auto const it = gAtlas.find(name); it != gAtlas.end()) return it->second;
    auto const uv = BlockGraphics::getTextureUVCoordinateSet(name, 0, 0);
    // An unknown name yields the "missing" tile, which would paint everything magenta.
    if (uv.sourceFileLocation->mPath->value.find("textures/entity/") == std::string::npos) {
        if (!gPackMissing)
            logger().error(
                "Texture '{}' is not in the terrain atlas (got '{}'). Is resource_packs/ next to the mod's dll?",
                name,
                uv.sourceFileLocation->mPath->value
            );
        gPackMissing = true;
        return std::nullopt;
    }
    core::AtlasRect const rect{uv._u0, uv._v0, uv._u1, uv._v1, uv.mPBRTextureDataHandle};
    gAtlas.emplace(name, rect);
    return rect;
}

// The name in our terrain_texture.json for a texture the game's own renderer uses, so nothing about colors or types has
// to be guessed: "textures/entity/bed/red" is "bbbe_bed_red".
std::optional<std::string> textureNameOf(ActorTextureInfo const& info, std::string_view folder) {
    auto const& location = info.mTexturePtrs->mColorTexture->mResourceLocationPtr;
    if (!location) return std::nullopt;
    std::string_view path = location->mPath->value;
    auto const       at   = path.rfind(folder);
    if (at == std::string_view::npos) return std::nullopt;
    path.remove_prefix(at + folder.size());
    if (auto const dot = path.find('.'); dot != std::string_view::npos) path = path.substr(0, dot);
    return std::string{path};
}

struct Texture {
    ModelKind   kind{};
    std::string name;
};

std::optional<Texture> containerTexture(std::string_view block, bool large) {
    using enum ModelKind;
    constexpr std::string_view Prefix = "minecraft:";
    if (!block.starts_with(Prefix)) return std::nullopt;
    block.remove_prefix(Prefix.size());

    if (block.ends_with("shulker_box")) {
        if (block == "undyed_shulker_box") return Texture{ShulkerBox, "bbbe_shulker_undyed"};
        auto const suffix = block.find("_shulker_box");
        if (suffix == std::string_view::npos) return std::nullopt;
        auto color = block.substr(0, suffix);
        if (color == "light_gray") color = "silver";
        return Texture{ShulkerBox, "bbbe_shulker_" + std::string{color}};
    }
    if (block == "ender_chest") return Texture{SingleChest, "bbbe_ender_chest"};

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

// ---- the game's own models ----

template <class Renderer>
Renderer const* rendererFor(BlockActorRendererId id) {
    auto  client = ll::service::getClientInstance();
    auto* level  = client ? client->getLevelRenderer() : nullptr;
    return level ? static_cast<Renderer const*>(level->mBlockEntityRenderDispatcher.mRenderers.get()[id].get()) : nullptr;
}

// Our copy of a model is only used while the game's one still consists of the same boxes.
bool hasBoxes(char const* what, std::initializer_list<ModelPart const*> parts, std::initializer_list<core::Vec3f> sizes) {
    static std::unordered_set<std::string> reported;
    std::string                            found;
    bool                                   same     = true;
    auto                                   expected = sizes.begin();
    for (auto const* part : parts)
        for (auto const& cube : part->mCubes.get()) {
            auto const& size  = cube.mSize.get();
            found            += fmt::format(" {}x{}x{}", size.x, size.y, size.z);
            same = same && expected != sizes.end() && std::abs(size.x - expected->x) < 0.01f
                && std::abs(size.y - expected->y) < 0.01f && std::abs(size.z - expected->z) < 0.01f;
            if (expected != sizes.end()) ++expected;
        }
    same = same && expected == sizes.end();
    if (!same && reported.emplace(what).second)
        logger().warn("The {} model of this game version is different, it stays vanilla. Its boxes:{}", what, found);
    return same;
}

// ---- parts ----

// The mesher has to put the block into some layer that uses the terrain atlas.
void ensureRenderLayer(Block const& block) {
    using enum BlockRenderLayer;
    auto* graphics = const_cast<BlockGraphics*>(BlockGraphics::getForBlock(block));
    if (!graphics) return;
    BlockRenderLayer const layer = graphics->mRenderLayer;
    if (layer == RenderlayerOpaque || layer == RenderlayerAlphatest || layer == RenderlayerAlphatestSingleSide) return;
    graphics->mRenderLayer = RenderlayerAlphatestSingleSide;
}

PartPtr makePart(Block const& block, core::Pos const& pos, core::Shape const& shape, core::AtlasRect const& atlas) {
    ensureRenderLayer(block);
    auto part          = std::make_shared<core::Part>();
    part->pos          = pos;
    part->block        = &block;
    part->shape        = shape;
    part->atlas        = atlas;
    part->keepsTerrain = shape.kind == ModelKind::Bell;
    return part;
}

std::vector<PartPtr> containerParts(BlockSource& region, ChestBlockActor& actor, Block const& block) {
    BlockPos const& pos     = actor.mPosition.get();
    bool const      large   = actor.mLargeChestPaired != nullptr;
    auto const      texture = containerTexture(block.getTypeName(), large);
    if (!texture) return {};
    auto const atlas = atlasRect(texture->name);
    if (!atlas) return {};

    if (texture->kind == ModelKind::ShulkerBox) {
        int const facing = static_cast<ShulkerBoxBlockActor&>(actor).mFacing;
        if (facing > 5) return {};
        return {makePart(block, toCore(pos), {texture->kind, 0, core::shulkerRotation(static_cast<core::Face>(facing))}, *atlas)};
    }

    auto const direction = block.getState<Direction::Type>(BuiltInBlockStates::CardinalDirection());
    if (!direction || static_cast<int>(*direction) > 3) return {};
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

// Every half of a bed is baked for itself.
std::vector<PartPtr> bedParts(BedBlockActor& actor, Block const& block) {
    auto const* renderer = rendererFor<BedRenderer>(BlockActorRendererId::Bed);
    int const   color    = actor.mDyeColor;
    if (!renderer || color < 0 || color > 15) return {};
    auto const& model = renderer->mBed.get();
    if (!hasBoxes(
            "bed",
            {&model.mBody.get(), &model.mLeg0.get(), &model.mLeg1.get(), &model.mLeg2.get(), &model.mLeg3.get()},
            {{16, 32, 6}, {3, 3, 3}, {3, 3, 3}, {3, 3, 3}, {3, 3, 3}}
        ))
        return {};
    auto const direction = block.getState<int>(VanillaStates::Direction());
    auto const isHead    = block.getState<bool>(VanillaStates::HeadPieceBit());
    auto const texture   = textureNameOf(renderer->mTextures[color].get(), "textures/entity/bed/");
    if (!direction || *direction < 0 || *direction > 3 || !isHead || !texture) return {};
    auto const atlas = atlasRect("bbbe_bed_" + *texture);
    if (!atlas) return {};
    auto const rotation = core::bedRotation(static_cast<core::Horizontal>(*direction));
    return {makePart(block, toCore(actor.mPosition.get()), {ModelKind::Bed, *isHead ? 0 : 1, rotation}, *atlas)};
}

std::vector<PartPtr> bellParts(BellBlockActor& actor, Block const& block) {
    auto const* renderer = rendererFor<BellBlockActorRenderer>(BlockActorRendererId::Bell);
    if (!renderer) return {};
    auto const& model = renderer->mBell.get();
    if (!hasBoxes("bell", {&model.mBellBody.get(), &model.mBellBase.get()}, {{6, 7, 6}, {8, 2, 8}})) return {};
    auto const atlas = atlasRect("bbbe_bell");
    if (!atlas) return {};
    return {makePart(block, toCore(actor.mPosition.get()), {ModelKind::Bell, 0, core::bellRotation()}, *atlas)};
}

// Dragon and piglin heads move, and the head of a player has a second layer.
std::vector<PartPtr> headParts(SkullBlockActor& actor, Block const& block) {
    using enum SkullBlock::SkullType;
    auto const* renderer = rendererFor<SkullBlockRenderer>(BlockActorRendererId::Skull);
    auto const  type     = actor.mSkullType;
    if (!renderer || (type != Skeleton && type != Wither && type != Zombie && type != Creeper)) return {};
    auto const& model = renderer->mSkullGeometry.get()[static_cast<std::size_t>(type)];
    if (!model || !hasBoxes("head", {&model->mHead.get()}, {{8, 8, 8}})) return {};
    auto const facing  = block.getState<int>(VanillaStates::FacingDirection());
    auto const texture = textureNameOf(renderer->mSkullTextures[static_cast<std::size_t>(type)].get(), "textures/entity/skulls/");
    if (!facing || !texture) return {};
    auto const atlas = atlasRect("bbbe_head_" + *texture);
    if (!atlas) return {};

    core::Shape shape;
    switch (*facing) {
    case 1:
        shape = core::floorHead(actor.mRotation);
        break;
    case 2:
        shape = core::wallHead(core::Horizontal::North);
        break;
    case 3:
        shape = core::wallHead(core::Horizontal::South);
        break;
    case 4:
        shape = core::wallHead(core::Horizontal::West);
        break;
    case 5:
        shape = core::wallHead(core::Horizontal::East);
        break;
    default:
        return {};
    }
    return {makePart(block, toCore(actor.mPosition.get()), shape, *atlas)};
}

} // namespace

void configureSubjects(Config const& config) { gConfig = config; }

bool canBeSubject(BlockActor const& actor) {
    switch (actor.mType) {
    case BlockActorType::Chest:
    case BlockActorType::EnderChest:
    case BlockActorType::ShulkerBox:
    case BlockActorType::Bed:
    case BlockActorType::Bell:
    case BlockActorType::Skull:
        return true;
    default:
        return false;
    }
}

bool isLidMoving(ChestBlockActor const& actor) {
    return actor.mIsOpen || actor.mOpenness > 0 || actor.mOldOpenness > 0;
}

std::optional<Subject> subjectOf(BlockActor& actor) {
    Subject subject{&actor, {&actor, toCore(actor.mPosition.get())}};
    switch (actor.mType) {
    case BlockActorType::Chest:
        if (!gConfig.chests) return std::nullopt;
        break;
    case BlockActorType::EnderChest:
        if (!gConfig.enderChests) return std::nullopt;
        break;
    case BlockActorType::ShulkerBox:
        if (!gConfig.shulkerBoxes) return std::nullopt;
        break;
    case BlockActorType::Bed:
        if (!gConfig.beds) return std::nullopt;
        return subject;
    case BlockActorType::Skull:
        if (!gConfig.heads) return std::nullopt;
        return subject;
    case BlockActorType::Bell:
        if (!gConfig.bells) return std::nullopt;
        subject.state.animating = gConfig.animations && static_cast<BellBlockActor&>(actor).mRinging;
        subject.signalsChange   = false;
        return subject;
    default:
        return std::nullopt;
    }
    auto& chest             = static_cast<ChestBlockActor&>(actor);
    subject.state.paired    = chest.mLargeChestPaired;
    subject.state.animating = gConfig.animations && isLidMoving(chest);
    if (chest.mLargeChestPaired && !chest.mPairLead) {
        // The record of a double chest belongs to its leading half.
        subject.trailing     = true;
        subject.state.actor  = static_cast<BlockActor*>(static_cast<ChestBlockActor*>(chest.mLargeChestPaired));
        subject.state.pos    = toCore(chest.mLargeChestPairedPosition.get());
        subject.state.paired = &chest;
    }
    return subject;
}

std::vector<PartPtr> makeParts(BlockSource& region, BlockActor& actor, Block const& block) {
    // Item icons, held items and moving blocks use actors that are not in the world.
    if (region.getBlockEntity(actor.mPosition.get()) != &actor) return {};
    switch (actor.mType) {
    case BlockActorType::Bed:
        return bedParts(static_cast<BedBlockActor&>(actor), block);
    case BlockActorType::Bell:
        return bellParts(static_cast<BellBlockActor&>(actor), block);
    case BlockActorType::Skull:
        return headParts(static_cast<SkullBlockActor&>(actor), block);
    default:
        return containerParts(region, static_cast<ChestBlockActor&>(actor), block);
    }
}

void forgetTextures() {
    gAtlas.clear();
    gPackMissing = false;
}

bool isPackMissing() { return gPackMissing; }

} // namespace bbbe::render
