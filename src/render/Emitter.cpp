#include "render/Emitter.h"

#include "mod/BetterBlockEntities.h"

#include "ll/api/io/Logger.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/phys/AABB.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <span>

namespace bbbe::render {

namespace {

// Neither the meaning of a set bit in the face mask nor the order of the bits is documented. The first cuboid finds out
// the meaning; the order is taken to be the game's face ids until a face shows up that was not asked for.
enum class MaskMeaning : int { Unknown, Draw, Skip };
constexpr unsigned       AllFaces = 0x3F;
std::atomic<MaskMeaning> gMaskMeaning{MaskMeaning::Unknown};
std::atomic<bool>        gMaskOrderKnown{true};

std::bitset<6> maskFor(unsigned faces, MaskMeaning meaning) {
    return std::bitset<6>{meaning == MaskMeaning::Skip ? ~faces & AllFaces : faces};
}

// Restores the shape the game had selected, also when a cuboid fails halfway.
class ShapeScope {
public:
    explicit ShapeScope(BlockTessellator& blocks)
    : mBlocks(blocks),
      mBox(blocks.mCurrentShapeBB.get()),
      mSet(blocks.mCurrentShapeSet),
      mBlock(blocks.mCurrentShapeBlock),
      mPos(blocks.mCurrentShapeBlockPos.get()) {}

    ShapeScope(ShapeScope const&)            = delete;
    ShapeScope& operator=(ShapeScope const&) = delete;

    ~ShapeScope() {
        mBlocks.mCurrentShapeBB.get()       = mBox;
        mBlocks.mCurrentShapeSet            = mSet;
        mBlocks.mCurrentShapeBlock          = mBlock;
        mBlocks.mCurrentShapeBlockPos.get() = mPos;
    }

    void select(core::Box const& box, Block const& block, BlockPos const& pos) {
        mBlocks.mCurrentShapeBB.get() = AABB{
            Vec3{box.min.x, box.min.y, box.min.z},
            Vec3{box.max.x, box.max.y, box.max.z}
        };
        mBlocks.mCurrentShapeSet            = true;
        mBlocks.mCurrentShapeBlock          = &block;
        mBlocks.mCurrentShapeBlockPos.get() = pos;
    }

private:
    BlockTessellator& mBlocks;
    AABB              mBox;
    bool              mSet;
    Block const*      mBlock;
    BlockPos          mPos;
};

// Vertices are stored relative to an origin the headers do not tell us: the world, the sub-chunk or the tessellator's
// own offset. The one that puts the quad on the cuboid is right.
struct PlacedQuad {
    core::MappedQuad quad;
    glm::vec3        origin; // where the block starts
};

std::optional<PlacedQuad> mapVertices(
    core::Part const&             part,
    int                           cuboid,
    std::span<glm::vec3 const, 4> vertices,
    BlockPos const&               pos,
    Vec3 const&                   offset
) {
    glm::vec3 const world{static_cast<float>(pos.x), static_cast<float>(pos.y), static_cast<float>(pos.z)};
    glm::vec3 const local{
        static_cast<float>(pos.x & 15),
        static_cast<float>(pos.y & 15),
        static_cast<float>(pos.z & 15)
    };
    glm::vec3 const shift{offset.x, offset.y, offset.z};
    for (auto const& origin : {local, world, world + shift, local + shift}) {
        std::array<core::Vec3f, 4> corners;
        for (int i = 0; i < 4; ++i) {
            auto const p = vertices[i] - origin;
            corners[i]   = {p.x, p.y, p.z};
        }
        // Far from the world origin a float cannot hold 1/16 exactly any more.
        float const reach     = std::max({std::abs(origin.x), std::abs(origin.y), std::abs(origin.z)});
        float const tolerance = std::clamp(reach * 0x1p-22f, 0.002f, 0.03f);
        if (auto quad = core::mapQuad(part.shape, cuboid, corners, tolerance)) return PlacedQuad{*quad, origin};
    }
    return std::nullopt;
}

// Logs once per session and model what shading the game put into the mesh, which the headers do not tell.
void logSample(core::Part const& part, mce::MeshData& mesh, std::size_t first) {
    static std::atomic<unsigned> seen{0};
    auto const                   bit = 1u << static_cast<unsigned>(part.shape.kind);
    if ((part.shape.kind != core::ModelKind::SingleChest && part.shape.kind != core::ModelKind::Bell)
        || (seen.fetch_or(bit) & bit))
        return;
    auto const& normals = mesh.mNormals.get();
    auto const& colors  = mesh.mColors.get();
    auto const  count   = mesh.mPositions->size();
    std::string text;
    for (auto i = first; i < count && i < first + 24; i += 4) {
        if (normals.size() == count)
            text += fmt::format(" ({:.0f},{:.0f},{:.0f})", normals[i].x, normals[i].y, normals[i].z);
        if (colors.size() == count) text += fmt::format(" {:08x} {:08x}", colors[i], colors[i + 2]);
    }
    BetterBlockEntities::getInstance().getSelf().getLogger().info(
        "Mesh sample {}: {} vertices, normals {}, colors {}, light {}, pbr {}, mers {}:{}",
        static_cast<int>(part.shape.kind),
        count - first,
        normals.size() == count,
        colors.size() == count,
        mesh.mTextureUVs[1]->size() == count,
        mesh.mPBRTextureIndices->size() == count ? static_cast<int>(mesh.mPBRTextureIndices.get()[first]) : -1,
        mesh.mMERS->size() == count,
        text
    );
}

} // namespace

bool emitPart(
    BlockTessellator& blocks,
    Tessellator&      tessellator,
    Block const&      block,
    BlockPos const&   pos,
    core::Part const& part
) {
    auto&      mesh      = tessellator.mMeshData.get();
    auto&      positions = mesh.mPositions.get();
    auto&      uvs       = mesh.mTextureUVs[0].get();
    auto&      pbr       = mesh.mPBRTextureIndices.get();
    auto&      normals   = mesh.mNormals.get();
    ShapeScope shape(blocks);
    auto const start = positions.size();

    for (int cuboid = 0; cuboid < core::cuboidCount(part.shape.kind); ++cuboid) {
        auto const bounds = core::cuboidBounds(part.shape, cuboid);
        if (!bounds) continue;
        shape.select(*bounds, block, pos);
        bool const moved = core::isMoved(part.shape, cuboid);

        auto const tessellate = [&](unsigned faces, MaskMeaning meaning) {
            auto const before = positions.size();
            blocks.tessellateBlockInWorld(tessellator, block, pos, maskFor(faces, meaning), nullptr);
            return positions.size() != before;
        };
        // Textures the quads added since `first`. Hidden faces collapse to a point, which the GPU discards.
        enum class Result { Ok, HiddenFace, Unexpected };
        auto const finish = [&](std::size_t first) {
            auto const last = positions.size();
            if ((last - first) % 4 != 0 || uvs.size() != last) return Result::Unexpected;
            bool hiddenFace = false;
            for (auto quad = first; quad < last; quad += 4) {
                auto const mapped = mapVertices(
                    part,
                    cuboid,
                    std::span<glm::vec3 const, 4>{positions.data() + quad, 4},
                    pos,
                    tessellator.mPostTransformOffset.get()
                );
                if (!mapped) return Result::Unexpected;
                auto const& atlas   = part.textures[mapped->quad.texture];
                bool const  visible = mapped->quad.visible;
                hiddenFace          = hiddenFace || !visible;
                for (int i = 0; i < 4; ++i) {
                    auto const& uv = mapped->quad.uv[i];
                    uvs[quad + i]  = {atlas.u0 + (atlas.u1 - atlas.u0) * uv.u, atlas.v0 + (atlas.v1 - atlas.v0) * uv.v};
                    if (pbr.size() == last) pbr[quad + i] = atlas.pbrHandle;
                    if (!visible) {
                        positions[quad + i] = positions[quad];
                        continue;
                    }
                    if (!moved) continue;
                    auto const& p       = mapped->quad.corners[i];
                    positions[quad + i] = mapped->origin + glm::vec3{p.x, p.y, p.z};
                    if (normals.size() != last) continue;
                    auto&      normal = normals[quad + i];
                    auto const n      = core::movedDirection(part.shape, cuboid, {normal.x, normal.y, normal.z});
                    normal            = {n.x, n.y, n.z, normal.w};
                }
            }
            return hiddenFace ? Result::HiddenFace : Result::Ok;
        };

        auto const first   = positions.size();
        auto       meaning = gMaskMeaning.load(std::memory_order_relaxed);
        if (meaning == MaskMeaning::Unknown) {
            // A shulker box walled in on all sides legitimately has no faces, so only a result settles it.
            for (auto const candidate : {MaskMeaning::Draw, MaskMeaning::Skip}) {
                if (!tessellate(AllFaces, candidate)) continue;
                gMaskMeaning.store(candidate, std::memory_order_relaxed);
                break;
            }
            if (finish(first) == Result::Unexpected) return false;
            continue;
        }
        if (gMaskOrderKnown.load(std::memory_order_relaxed)) {
            tessellate(core::visibleFaces(part.shape, cuboid), meaning);
            auto const result = finish(first);
            if (result == Result::Unexpected) return false;
            if (result == Result::Ok) continue;
            // The bits are in another order, so faces may be missing as well: drop these and take all of them.
            gMaskOrderKnown.store(false, std::memory_order_relaxed);
            for (auto i = first; i < positions.size(); ++i) positions[i] = positions[first];
        }
        auto const again = positions.size();
        tessellate(AllFaces, meaning);
        if (finish(again) == Result::Unexpected) return false;
    }
    if (positions.size() > start) logSample(part, mesh, start);
    return true;
}

} // namespace bbbe::render
