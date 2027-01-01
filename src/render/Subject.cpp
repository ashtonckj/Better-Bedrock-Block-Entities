#include "render/Subject.h"

#include "mod/BetterBlockEntities.h"
#include "render/BannerArt.h"
#include "render/GameRenderers.h"
#include "render/ModelWatch.h"

#include "ll/api/io/Logger.h"
#include "mc/client/model/geom/Cube.h"
#include "mc/client/model/geom/ModelPart.h"
#include "mc/client/model/models/BedModel.h"
#include "mc/client/model/models/BellModel.h"
#include "mc/client/model/models/PiglinHeadModel.h"
#include "mc/client/model/models/SerializedActorModel.h"
#include "mc/client/model/models/SkeletonHeadModel.h"
#include "mc/client/renderer/actor/ActorTextureInfo.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/blockactor/BedRenderer.h"
#include "mc/client/renderer/blockactor/BellBlockActorRenderer.h"
#include "mc/client/renderer/blockactor/CopperGolemStatueRenderer.h"
#include "mc/client/renderer/blockactor/SkullBlockRenderer.h"
#include "mc/client/renderer/texture/TextureUVCoordinateSet.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/actor/BannerBlockActor.h"
#include "mc/world/level/block/actor/BedBlockActor.h"
#include "mc/world/level/block/actor/BellBlockActor.h"
#include "mc/world/level/block/actor/DecoratedPotBlockActor.h"
#include "mc/world/level/block/actor/PistonBlockActor.h"
#include "mc/world/level/block/actor/SerializedActorBlockActor.h"
#include "mc/world/level/block/actor/ShulkerBoxBlockActor.h"
#include "mc/world/level/block/actor/SignBlockActor.h"
#include "mc/world/level/block/actor/SkullBlockActor.h"
#include "mc/world/level/block/states/BuiltInBlockStates.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <iterator>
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
    std::string const& path = uv.sourceFileLocation->mPath->value;
    bool const         found =
        path.find("missing") == std::string::npos
        && (path.find("textures/entity/") != std::string::npos || path.find("textures/blocks/") != std::string::npos);
    if (!found) {
        if (!gPackMissing)
            logger().error(
                "Texture '{}' is not in the terrain atlas (got '{}'). Is resource_packs/ next to the mod's dll?",
                name,
                path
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

std::string oxidationOf(std::string_view block) {
    for (std::string_view const stage : {"exposed", "weathered", "oxidized"})
        if (block.find(stage) != std::string_view::npos) return std::string{stage};
    return "default";
}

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
        name = "bbbe_copper_chest_" + oxidationOf(block);
    } else {
        return std::nullopt;
    }
    return large ? Texture{DoubleChest, name + "_double"} : Texture{SingleChest, name};
}

// ---- the game's own models ----

// Says once per reason why something stays vanilla; without this a mistake in here is invisible.
std::vector<PartPtr> refuse(std::string const& reason) {
    static std::unordered_set<std::string> reported;
    if (reported.size() < 64 && reported.insert(reason).second) logger().warn("Staying vanilla: {}", reason);
    return {};
}

// Our copy of a model is only used while the game's one still consists of the same boxes, as far as it tells: once a
// model is compiled the sizes may be gone, which reads as zero.
std::optional<std::string>
differentBoxes(std::initializer_list<ModelPart const*> parts, std::initializer_list<core::Vec3f> sizes) {
    std::string found;
    bool        same     = true;
    bool        known    = false;
    auto        expected = sizes.begin();
    for (auto const* part : parts)
        for (auto const& cube : part->mCubes.get()) {
            auto const& size  = cube.mSize.get();
            found            += fmt::format(" {}x{}x{}", size.x, size.y, size.z);
            known             = known || size.x != 0 || size.y != 0 || size.z != 0;
            same              = same && expected != sizes.end() && std::abs(size.x - expected->x) < 0.01f
                             && std::abs(size.y - expected->y) < 0.01f && std::abs(size.z - expected->z) < 0.01f;
            if (expected != sizes.end()) ++expected;
        }
    if (!known || (same && expected == sizes.end())) return std::nullopt;
    return found;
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
    part->textures[0]  = atlas;
    part->keepsTerrain = shape.kind == ModelKind::Bell || shape.kind == ModelKind::PistonHead;
    return part;
}

std::vector<PartPtr> containerParts(BlockSource& region, ChestBlockActor& actor, Block const& block) {
    BlockPos const& pos     = actor.mPosition.get();
    bool const      large   = actor.mLargeChestPaired != nullptr;
    auto const      texture = containerTexture(block.getTypeName(), large);
    if (!texture) return refuse("unknown container " + block.getTypeName());
    auto const atlas = atlasRect(texture->name);
    if (!atlas) return {};

    if (texture->kind == ModelKind::ShulkerBox) {
        int const facing = static_cast<ShulkerBoxBlockActor&>(actor).mFacing;
        if (facing > 5) return {};
        return {makePart(
            block,
            toCore(pos),
            {texture->kind, 0, core::shulkerRotation(static_cast<core::Face>(facing))},
            *atlas
        )};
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
    if (!renderer || color < 0 || color > 15) return refuse(fmt::format("bed with color {}", color));
    auto const& model = renderer->mBed.get();
    if (auto const boxes = differentBoxes(
            {
                &model.mBody.get(),
                &model.mLeg0.get(),
                &model.mLeg1.get(),
                &model.mLeg2.get(),
                &model.mLeg3.get()
    },
            {{16, 32, 6}, {10, 1, 3}, {10, 1, 3}, {1, 26, 3}, {1, 26, 3}, {3, 3, 3}, {3, 3, 3}, {3, 3, 3}, {3, 3, 3}}
        ))
        return refuse("the bed model of this game version is different:" + *boxes);
    auto const direction = block.getState<int>(VanillaStates::Direction());
    auto const isHead    = block.getState<bool>(VanillaStates::HeadPieceBit());
    if (!direction || *direction < 0 || *direction > 3 || !isHead) return refuse("bed without a direction");
    auto const texture = textureNameOf(renderer->mTextures[color].get(), "textures/entity/bed/");
    if (!texture) return refuse(fmt::format("unknown texture for bed color {}", color));
    auto const atlas = atlasRect("bbbe_bed_" + *texture);
    if (!atlas) return {};
    auto const rotation = core::bedRotation(static_cast<core::Horizontal>(*direction));
    return {makePart(block, toCore(actor.mPosition.get()), {ModelKind::Bed, *isHead ? 0 : 1, rotation}, *atlas)};
}

std::vector<PartPtr> bellParts(BellBlockActor& actor, Block const& block) {
    if (auto const* renderer = rendererFor<BellBlockActorRenderer>(BlockActorRendererId::Bell)) {
        auto const& model = renderer->mBell.get();
        if (auto const boxes = differentBoxes(
                {
                    &model.mBellBody.get(),
                    &model.mBellBase.get()
        },
                {{6, 7, 6}, {8, 2, 8}}
            ))
            return refuse("the bell model of this game version is different:" + *boxes);
    }
    auto const atlas = atlasRect("bbbe_bell");
    if (!atlas) return {};
    return {makePart(block, toCore(actor.mPosition.get()), {ModelKind::Bell, 0, core::bellRotation()}, *atlas)};
}

struct HeadType {
    std::string_view      block;
    SkullBlock::SkullType type; // for the one block that all heads shared in the past
    ModelKind             kind;
    char const*           texture;
};

constexpr HeadType HeadTypes[]{
    {"minecraft:skeleton_skull",        SkullBlock::SkullType::Skeleton, ModelKind::MobHead,    "bbbe_head_skeleton"       },
    {"minecraft:wither_skeleton_skull", SkullBlock::SkullType::Wither,   ModelKind::MobHead,    "bbbe_head_wither_skeleton"},
    {"minecraft:zombie_head",           SkullBlock::SkullType::Zombie,   ModelKind::MobHead,    "bbbe_head_zombie"         },
    {"minecraft:player_head",           SkullBlock::SkullType::Char,     ModelKind::PlayerHead, "bbbe_head_player"         },
    {"minecraft:creeper_head",          SkullBlock::SkullType::Creeper,  ModelKind::MobHead,    "bbbe_head_creeper"        },
    {"minecraft:dragon_head",           SkullBlock::SkullType::Dragon,   ModelKind::DragonHead, "bbbe_head_dragon"         },
    {"minecraft:piglin_head",           SkullBlock::SkullType::Piglin,   ModelKind::PiglinHead, "bbbe_head_piglin"         },
};

HeadType const* headTypeOf(SkullBlockActor const& actor, Block const& block) {
    auto const& name = block.getTypeName();
    auto const* type = std::find_if(std::begin(HeadTypes), std::end(HeadTypes), [&](HeadType const& t) {
        return t.block == name || (name == "minecraft:skull" && t.type == actor.mSkullType);
    });
    return type != std::end(HeadTypes) ? type : nullptr;
}

// 1 on the floor, 2 to 5 on a wall. Other values can be set with /fill, and then the game puts the head somewhere as
// well. Which wall that is shows in its position; nullopt as long as that is not measured.
std::optional<int> headFacing(HeadType const& type, Block const& block) {
    int const facing = block.getState<int>(VanillaStates::FacingDirection()).value_or(0);
    if (facing >= 1 && facing <= 5) return facing;
    constexpr int Fallback = 5;
    if (type.kind != ModelKind::MobHead && type.kind != ModelKind::PlayerHead) return Fallback;
    auto const* placement = placementOf(block);
    if (!placement) return placementState(block) == Measured::NotYet ? std::nullopt : std::optional{Fallback};
    float const x = placement->m[0][3], z = placement->m[2][3];
    if (z > 0.6f) return 2;
    if (z < 0.4f) return 3;
    if (x > 0.6f) return 4;
    return x < 0.4f ? 5 : 1;
}

// For the log: how large the parts of the game's own piglin head are. Ours follows geometry.piglin.
void reportPiglinHead() {
    static bool reported = false;
    auto const* renderer = rendererFor<SkullBlockRenderer>(BlockActorRendererId::Skull);
    if (reported || !renderer || !renderer->mPiglinHeadModel.get()) return;
    reported          = true;
    auto const& model = *renderer->mPiglinHeadModel.get();
    std::string text;
    for (auto const* part : {&model.mHead.get(), &model.mLeftEar.get(), &model.mRightEar.get()}) {
        auto const& scale  = part->mScale.get();
        auto const& box    = part->mAABB.get();
        text              += fmt::format(
            " [scale {:.3f} {:.3f} {:.3f}, box {:.3f} {:.3f} {:.3f} to {:.3f} {:.3f} {:.3f}]",
            scale.x,
            scale.y,
            scale.z,
            box.min.x,
            box.min.y,
            box.min.z,
            box.max.x,
            box.max.y,
            box.max.z
        );
    }
    logger().info("Piglin head of the game:{}", text);
}

std::vector<PartPtr> headParts(SkullBlockActor& actor, Block const& block) {
    auto const* type = headTypeOf(actor, block);
    if (!type) return refuse("unknown head " + block.getTypeName());
    auto const facing = headFacing(*type, block);
    if (!facing) return {};
    auto const atlas = atlasRect(type->texture);
    if (!atlas) return {};
    if (type->kind == ModelKind::PiglinHead) reportPiglinHead();

    constexpr core::Horizontal
        Walls[]{core::Horizontal::North, core::Horizontal::South, core::Horizontal::West, core::Horizontal::East};
    auto const shape =
        *facing == 1 ? core::floorHead(type->kind, actor.mRotation) : core::wallHead(type->kind, Walls[*facing - 2]);
    return {makePart(block, toCore(actor.mPosition.get()), shape, *atlas)};
}

// ---- signs ----

std::optional<core::Horizontal> wallFacing(Block const& block) {
    switch (block.getState<int>(VanillaStates::FacingDirection()).value_or(0)) {
    case 2:
        return core::Horizontal::North;
    case 3:
        return core::Horizontal::South;
    case 4:
        return core::Horizontal::West;
    case 5:
        return core::Horizontal::East;
    default:
        return std::nullopt;
    }
}

bool hasText(SignBlockActor const& sign) {
    for (auto const* side : {sign.mTextFront.get(), sign.mTextBack.get()})
        if (side && (!side->mMessage->empty() || !side->mTextObjectString->empty())) return true;
    return false;
}

std::vector<PartPtr> signParts(SignBlockActor& actor, Block const& block) {
    if (hasText(actor) && !canHideBoards()) return {};
    // The game draws the first one of every kind; see isReadyToBake().
    if (placementState(block) == Measured::NotYet) return {};
    constexpr std::string_view Prefix = "minecraft:";
    std::string_view           name   = block.getTypeName();
    if (name.starts_with(Prefix)) name.remove_prefix(Prefix.size());
    auto const woodBefore = [&](std::string_view suffix) -> std::optional<std::string> {
        if (!name.ends_with(suffix)) return std::nullopt;
        auto wood = name.substr(0, name.size() - suffix.size());
        if (wood.empty()) return "oak";
        if (!wood.ends_with('_')) return std::nullopt;
        wood.remove_suffix(1);
        return std::string{wood};
    };

    std::string texture;
    ModelKind   kind{};
    float       degrees{};
    int const   turn = block.getState<int>(VanillaStates::StandingRotation()).value_or(0);
    // What the game does with a direction that makes no sense is part of what was measured.
    auto const facing = wallFacing(block).value_or(core::Horizontal::South);
    if (auto const hangingWood = woodBefore("hanging_sign")) {
        texture             = "bbbe_hanging_sign_" + *hangingWood;
        bool const hanging  = block.getState<bool>(VanillaStates::HangingBit()).value_or(false);
        bool const attached = block.getState<bool>(VanillaStates::AttachedBit()).value_or(false);
        if (hanging && attached) {
            kind    = ModelKind::AttachedHangingSign;
            degrees = static_cast<float>(turn) * 22.5f;
        } else {
            kind    = hanging ? ModelKind::CeilingHangingSign : ModelKind::WallHangingSign;
            degrees = core::degreesOf(facing);
        }
    } else if (auto const standingWood = woodBefore("standing_sign")) {
        texture = "bbbe_sign_" + *standingWood;
        kind    = ModelKind::StandingSign;
        degrees = static_cast<float>(turn) * 22.5f;
    } else if (auto const wallWood = woodBefore("wall_sign")) {
        texture = "bbbe_sign_" + *wallWood;
        kind    = ModelKind::WallSign;
        degrees = core::degreesOf(facing);
    } else {
        return refuse("unknown sign " + block.getTypeName());
    }
    auto const atlas = atlasRect(texture);
    if (!atlas) return {};
    auto shape = core::sign(kind, degrees);
    if (auto const* placement = placementOf(block)) {
        shape.placement = *placement;
        // The matrix says 2/3, but next to each other on a recording the game's board is 3.3% smaller than that.
        bool const hangs = kind != ModelKind::StandingSign && kind != ModelKind::WallSign;
        if (!hangs && std::abs(placement->scale() - 2.0f / 3) < 0.002f) shape.placement->resize(0.9672f);
    }
    return {makePart(block, toCore(actor.mPosition.get()), shape, *atlas)};
}

// ---- banners ----

std::vector<PartPtr> bannerParts(BannerBlockActor& actor, Block const& block) {
    auto const cloth   = atlasRect("bbbe_banner");
    auto const illager = atlasRect("bbbe_banner_illager");
    auto const flag    = paintFlag(actor);
    if (!cloth || !illager || !flag) return {};
    bool const  standing = block.getTypeName().find("standing") != std::string::npos;
    int const   turn     = block.getState<int>(VanillaStates::StandingRotation()).value_or(0);
    float const degrees  = standing ? static_cast<float>(turn) * 22.5f
                                    : core::degreesOf(wallFacing(block).value_or(core::Horizontal::South));
    auto const  shape    = core::banner(standing ? ModelKind::StandingBanner : ModelKind::WallBanner, degrees, flag);
    auto        part     = makePart(block, toCore(actor.mPosition.get()), shape, *cloth);
    part->textures[IllagerTexture] = *illager;
    return {part};
}

// ---- decorated pots ----

std::string potTextureName(std::string const& item) {
    constexpr std::string_view Prefix = "minecraft:", Suffix = "_pottery_sherd";
    std::string_view           name = item;
    if (name.starts_with(Prefix)) name.remove_prefix(Prefix.size());
    if (!name.ends_with(Suffix)) return "bbbe_pot_side"; // a brick
    name.remove_suffix(Suffix.size());
    return "bbbe_pot_" + std::string{name};
}

std::vector<PartPtr> potParts(DecoratedPotBlockActor& actor, Block const& block) {
    auto direction = block.getState<int>(VanillaStates::Direction());
    if (!direction) direction = block.getState<int>(BuiltInBlockStates::CardinalDirection());
    if (!direction || *direction < 0 || *direction > 3) return refuse("decorated pot without a direction");
    auto const clay = atlasRect("bbbe_pot_base");
    if (!clay) return {};
    // The state is where the player looked; the front of the pot faces the player.
    auto const front = static_cast<core::Horizontal>((*direction + 2) % 4);
    auto       part  = makePart(block, toCore(actor.mPosition.get()), core::decoratedPot(front), *clay);
    for (std::size_t i = 0; i < 4; ++i) {
        auto const side = atlasRect(potTextureName(actor.mSherdItemNames.get()[i]));
        if (!side) return {};
        part->textures[i + 1] = *side;
    }
    return {part};
}

// ---- pistons ----

// Long enough for the animations of the game and of OptiPiston to end, which take four ticks at most. One that moves
// again soon is part of a running machine and stays out of the terrain for longer, as every move costs rebuilds.
constexpr int PistonRestTicks = 6, MachineRestTicks = 40;

// A piston moves for a tenth of a second, so it cannot wait long for the terrain to let go of it.
constexpr std::int64_t PistonHoldMs = 50;

int gTime{};

struct PistonMove {
    int  last{};    // when it was last seen moving
    bool machine{}; // it had just come to rest before that
};

std::unordered_map<BlockActor const*, PistonMove> gPistonMoves; // main thread

void notePistonMove(BlockActor const* piston) {
    auto const [it, isNew] = gPistonMoves.try_emplace(piston, PistonMove{gTime});
    if (isNew) return;
    auto& move   = it->second;
    move.machine = move.machine || gTime - move.last >= 4;
    move.last    = gTime;
}

bool isPistonMoving(PistonBlockActor const& piston) {
    PistonState const state    = piston.mState;
    float const       expected = state == PistonState::Expanded ? 1.0f : 0.0f;
    bool const        moving   = (state != PistonState::Expanded && state != PistonState::Retracted)
                              || piston.mProgress != expected || piston.mLastProgress != expected;
    if (moving) {
        notePistonMove(&piston);
        return true;
    }
    if (gPistonMoves.empty()) return false;
    auto const it = gPistonMoves.find(&piston);
    if (it == gPistonMoves.end()) return false;
    int const since = gTime - it->second.last;
    if (since >= 0 && since < (it->second.machine ? MachineRestTicks : PistonRestTicks)) return true;
    if (since < 0 || since >= MachineRestTicks) gPistonMoves.erase(it);
    return false;
}

std::vector<PartPtr> pistonParts(BlockSource& region, PistonBlockActor& piston, Block const& block) {
    auto const atlas = atlasRect(piston.mSticky ? "bbbe_piston_arm_sticky" : "bbbe_piston_arm");
    if (!atlas) return {};
    BlockPos const& step = piston.getFacingDir(region);
    core::Face      facing{};
    if (step.y != 0) facing = step.y > 0 ? core::Face::Up : core::Face::Down;
    else if (step.z != 0) facing = step.z > 0 ? core::Face::South : core::Face::North;
    else if (step.x != 0) facing = step.x > 0 ? core::Face::East : core::Face::West;
    else return refuse("piston without a direction");

    BlockPos const& pos = piston.mPosition.get();
    if (piston.mState != PistonState::Expanded)
        return {makePart(block, toCore(pos), core::piston(ModelKind::PistonHead, facing), *atlas)};
    // The arm belongs to the block in front, which has the light for it. The body draws itself.
    BlockPos const front{pos.x + step.x, pos.y + step.y, pos.z + step.z};
    auto const&    arm = region.getBlock(front);
    if (arm.getTypeName().find("piston_arm") == std::string::npos) return {};
    return {makePart(arm, toCore(front), core::piston(ModelKind::PistonArm, facing), *atlas)};
}

// ---- motion ----

// Bells do not tell when they were hit.
std::unordered_map<BlockActor const*, int> gBellHits; // main thread

float ringingTicks(BellBlockActor const& bell, float alpha) {
    if (!bell.mRinging) {
        gBellHits.erase(&bell);
        return 0;
    }
    auto const [it, isNew] = gBellHits.try_emplace(&bell, gTime);
    if (!isNew && (gTime < it->second || gTime - it->second > 60)) it->second = gTime;
    return static_cast<float>(gTime - it->second) + alpha;
}

// ---- copper golem statues ----

constexpr ModelKind
    GolemPoses[]{ModelKind::StandingGolem, ModelKind::SittingGolem, ModelKind::RunningGolem, ModelKind::StarGolem};

std::optional<std::size_t> golemPose(BlockActor const& actor) {
    int const pose = static_cast<SerializedActorBlockActor const&>(actor).mPose;
    if (pose < 0 || pose >= static_cast<int>(std::size(GolemPoses))) return std::nullopt;
    return static_cast<std::size_t>(pose);
}

std::vector<PartPtr> golemParts(BlockActor& actor, Block const& block) {
    // The game draws the first one of every kind; see isReadyToBake().
    if (placementState(block) == Measured::NotYet) return {};
    auto const pose = golemPose(actor);
    if (!pose) return refuse("copper golem statue in an unknown pose");
    auto const atlas = atlasRect("bbbe_copper_golem_" + oxidationOf(block.getTypeName()));
    if (!atlas) return {};
    auto const direction = block.getState<Direction::Type>(BuiltInBlockStates::CardinalDirection());
    int const  facing    = direction ? static_cast<int>(*direction) & 3 : 0;
    auto       shape     = core::golem(GolemPoses[*pose], static_cast<core::Horizontal>(facing));
    if (auto const* placement = placementOf(block)) {
        // Only if the feet are in the middle of the block, near the ground. The model may be built in another way.
        auto const feet = placement->point({0, 24, 0});
        if (std::abs(feet.x - 0.5f) < 0.1f && std::abs(feet.z - 0.5f) < 0.1f && std::abs(feet.y) < 0.2f)
            shape.placement = *placement;
    }
    return {makePart(block, toCore(actor.mPosition.get()), shape, *atlas)};
}

Model* golemModel(BlockActor const& actor) {
    auto*      renderer = rendererFor<CopperGolemStatueRenderer>(BlockActorRendererId::CopperGolemStatue);
    auto const pose     = golemPose(actor);
    if (!renderer || !pose || *pose >= renderer->mModels->size()) return nullptr;
    return &renderer->mModels.get()[*pose];
}

// The game's model of a head, if it is one that can be measured.
Model* mobHeadModel(SkullBlockActor const& actor, Block const& block) {
    auto const* type     = headTypeOf(actor, block);
    auto*       renderer = rendererFor<SkullBlockRenderer>(BlockActorRendererId::Skull);
    if (!type || !renderer || (type->kind != ModelKind::MobHead && type->kind != ModelKind::PlayerHead)) return nullptr;
    return renderer->mSkullGeometry.get()[static_cast<std::size_t>(type->type)].get();
}

} // namespace

bool isReadyToBake(BlockActor const& actor, Block const& block) {
    switch (actor.mType) {
    case BlockActorType::Sign:
    case BlockActorType::HangingSign:
    case BlockActorType::Skull:
    case BlockActorType::CopperGolemStatue:
        return placementState(block) != Measured::NotYet;
    default:
        return false;
    }
}

Model* modelToMeasure(BlockActor const& actor, Block const& block) {
    switch (actor.mType) {
    case BlockActorType::Skull:
        return mobHeadModel(static_cast<SkullBlockActor const&>(actor), block);
    case BlockActorType::CopperGolemStatue:
        return golemModel(actor);
    default:
        return nullptr;
    }
}

void configureSubjects(Config const& config) { gConfig = config; }

bool canBeSubject(BlockActor const& actor) {
    switch (actor.mType) {
    case BlockActorType::Chest:
    case BlockActorType::EnderChest:
    case BlockActorType::ShulkerBox:
    case BlockActorType::Bed:
    case BlockActorType::Bell:
    case BlockActorType::Skull:
    case BlockActorType::Sign:
    case BlockActorType::HangingSign:
    case BlockActorType::DecoratedPot:
    case BlockActorType::Banner:
    case BlockActorType::CopperGolemStatue:
    case BlockActorType::PistonArm:
        return true;
    default:
        return false;
    }
}

static std::optional<Subject> bakeableSubjectOf(BlockActor& actor);

bool isLidMoving(ChestBlockActor const& actor) {
    return actor.mIsOpen || actor.mOpenness > 0 || actor.mOldOpenness > 0;
}

// When baking is switched off everything returns to vanilla the way a container does whose lid moves.
std::optional<Subject> subjectOf(BlockActor& actor) {
    auto subject = bakeableSubjectOf(actor);
    if (subject && !gConfig.enabled) subject->state.animating = true;
    return subject;
}

static std::optional<Subject> bakeableSubjectOf(BlockActor& actor) {
    Subject subject{
        &actor,
        {&actor, toCore(actor.mPosition.get())}
    };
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
        // The color arrives after the block, like the turn of a head and the designs of a pot.
        subject.state.variant = static_cast<std::uint64_t>(static_cast<BedBlockActor&>(actor).mDyeColor);
        return subject;
    case BlockActorType::Skull:
        if (!gConfig.heads) return std::nullopt;
        // Powered dragon and piglin heads move their mouths and ears.
        subject.state.animating = gConfig.animations && static_cast<SkullBlockActor&>(actor).mIsDoingAnimation;
        subject.state.variant =
            std::bit_cast<std::uint32_t>(static_cast<float>(static_cast<SkullBlockActor&>(actor).mRotation));
        return subject;
    case BlockActorType::Sign:
    case BlockActorType::HangingSign: {
        if (!gConfig.signs) return std::nullopt;
        subject.textOnTop = hasText(static_cast<SignBlockActor&>(actor));
        // Without the means to draw only the text, a sign that gets some has to leave the terrain again.
        subject.state.variant = subject.textOnTop && !canHideBoards() ? 1 : 0;
        return subject;
    }
    case BlockActorType::Banner:
        if (!gConfig.banners) return std::nullopt;
        subject.state.variant = flagVariant(static_cast<BannerBlockActor&>(actor));
        return subject;
    case BlockActorType::PistonArm: {
        if (!gConfig.pistons) return std::nullopt;
        auto const& piston      = static_cast<PistonBlockActor&>(actor);
        subject.state.animating = isPistonMoving(piston);
        subject.state.holdMs    = PistonHoldMs;
        subject.state.variant   = (piston.mSticky ? 2u : 0u) | (piston.mState == PistonState::Expanded ? 1u : 0u);
        return subject;
    }
    case BlockActorType::CopperGolemStatue:
        if (!gConfig.copperGolemStatues) return std::nullopt;
        subject.state.variant =
            static_cast<std::uint32_t>(static_cast<int>(static_cast<SerializedActorBlockActor&>(actor).mPose));
        return subject;
    case BlockActorType::DecoratedPot: {
        if (!gConfig.decoratedPots) return std::nullopt;
        auto& pot               = static_cast<DecoratedPotBlockActor&>(actor);
        subject.state.animating = gConfig.animations && pot.mAnimation != DecoratedPotAnimation::Idle;
        std::uint64_t designs   = 0;
        for (auto const& item : pot.mSherdItemNames.get())
            designs = designs * 0x9E3779B97F4A7C15ull + std::hash<std::string>{}(item);
        subject.state.variant = designs;
        return subject;
    }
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
    if (!gConfig.enabled) return {};
    // Item icons, held items and moving blocks use actors that are not in the world.
    if (region.getBlockEntity(actor.mPosition.get()) != &actor) return {};
    switch (actor.mType) {
    case BlockActorType::Bed:
        return bedParts(static_cast<BedBlockActor&>(actor), block);
    case BlockActorType::Bell:
        return bellParts(static_cast<BellBlockActor&>(actor), block);
    case BlockActorType::Skull:
        return headParts(static_cast<SkullBlockActor&>(actor), block);
    case BlockActorType::Sign:
    case BlockActorType::HangingSign:
        return signParts(static_cast<SignBlockActor&>(actor), block);
    case BlockActorType::Banner:
        return bannerParts(static_cast<BannerBlockActor&>(actor), block);
    case BlockActorType::PistonArm:
        return pistonParts(region, static_cast<PistonBlockActor&>(actor), block);
    case BlockActorType::CopperGolemStatue:
        return golemParts(actor, block);
    case BlockActorType::DecoratedPot:
        return potParts(static_cast<DecoratedPotBlockActor&>(actor), block);
    default:
        return containerParts(region, static_cast<ChestBlockActor&>(actor), block);
    }
}

std::vector<PartPtr> makeMovingParts(BlockSource& region, BlockActor& actor, Block const& block, float alpha) {
    switch (actor.mType) {
    case BlockActorType::Chest:
    case BlockActorType::EnderChest:
    case BlockActorType::ShulkerBox:
    case BlockActorType::Bell:
    case BlockActorType::DecoratedPot:
    case BlockActorType::Skull:
        break;
    default:
        return {};
    }
    auto parts = makeParts(region, actor, block);
    if (parts.empty()) return parts;
    auto& shape = parts.front()->shape;
    switch (actor.mType) {
    case BlockActorType::Bell: {
        auto const& bell  = static_cast<BellBlockActor&>(actor);
        float const ticks = ringingTicks(bell, alpha);
        if (ticks > 0)
            shape = core::ringing(
                shape,
                static_cast<core::Horizontal>(static_cast<int>(bell.mMovementDirection) & 3),
                ticks
            );
        break;
    }
    case BlockActorType::DecoratedPot: {
        auto const&                 pot       = static_cast<DecoratedPotBlockActor&>(actor);
        DecoratedPotAnimation const animation = pot.mAnimation;
        if (animation == DecoratedPotAnimation::Idle) break;
        bool const  success  = animation == DecoratedPotAnimation::WobbleSuccess;
        float const progress = (static_cast<float>(pot.mAnimationTick) + alpha) / (success ? 7.0f : 10.0f);
        if (progress > 0 && progress < 1) shape = core::wobbling(shape, success, progress);
        break;
    }
    case BlockActorType::Skull: {
        auto const& skull = static_cast<SkullBlockActor&>(actor);
        if (!skull.mIsDoingAnimation) break;
        shape.moving = true;
        shape.motion = static_cast<float>(skull.mAnimationTickCount) + alpha;
        break;
    }
    default: {
        auto const& chest    = static_cast<ChestBlockActor&>(actor);
        float const before   = chest.mOldOpenness;
        float const openness = before + (chest.mOpenness - before) * alpha;
        if (openness <= 0) break;
        for (auto const& part : parts) {
            part->shape.moving = true;
            part->shape.motion = std::min(openness, 1.0f);
        }
    }
    }
    return parts;
}

void setSubjectTime(int ticks) {
    gTime = ticks;
    // Those that were broken or unloaded meanwhile.
    if (gPistonMoves.size() + gBellHits.size() < 1024) return;
    std::erase_if(gPistonMoves, [](auto const& entry) { return gTime - entry.second.last > 200; });
    std::erase_if(gBellHits, [](auto const& entry) { return gTime - entry.second > 200; });
}

unsigned pistonActivity(BlockActor const& actor) {
    if (actor.mType != BlockActorType::PistonArm) return 0;
    auto const& piston = static_cast<PistonBlockActor const&>(actor);
    auto const  state  = [](PistonState s) { return static_cast<unsigned>(s) & 3u; };
    return 1 | state(piston.mState) << 1 | state(piston.mNewState) << 3;
}

void wakePiston(BlockActor const& actor) { notePistonMove(&actor); }

bool isPistonIdle(BlockActor const& actor) {
    if (actor.mType != BlockActorType::PistonArm || !gConfig.pistons) return false;
    auto const& piston = static_cast<PistonBlockActor const&>(actor);
    return piston.mState == piston.mNewState && !isPistonMoving(piston);
}

void forgetTextures() {
    gAtlas.clear();
    gPackMissing = false;
    forgetBannerArt();
}

bool isPackMissing() { return gPackMissing; }

} // namespace bbbe::render
