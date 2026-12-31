#include "render/Emitter.h"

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

// Whether a set bit in the face mask means "draw" is not documented, so the first chest finds out.
constexpr unsigned long long DrawMask = 0x3F;
constexpr unsigned long long SkipMask = 0x00;
std::atomic<int>             gFaceMask{-1};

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
        mBlocks.mCurrentShapeBB.get() =
            AABB{Vec3{box.min.x, box.min.y, box.min.z}, Vec3{box.max.x, box.max.y, box.max.z}};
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
std::optional<core::MappedQuad> mapVertices(
    core::Part const&            part,
    int                          cuboid,
    std::span<glm::vec3 const, 4> vertices,
    BlockPos const&              pos,
    Vec3 const&                  offset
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
        if (auto quad = core::mapQuad(part.shape, cuboid, corners, tolerance)) return quad;
    }
    return std::nullopt;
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
    ShapeScope shape(blocks);

    for (int cuboid = 0; cuboid < core::cuboidCount(part.shape.kind); ++cuboid) {
        auto const bounds = core::cuboidBounds(part.shape, cuboid);
        if (!bounds) continue;
        shape.select(*bounds, block, pos);

        auto const first      = positions.size();
        auto const tessellate = [&](unsigned long long mask) {
            blocks.tessellateBlockInWorld(tessellator, block, pos, std::bitset<6>{mask}, nullptr);
            return positions.size() != first;
        };
        int const known = gFaceMask.load(std::memory_order_relaxed);
        if (known >= 0) {
            tessellate(static_cast<unsigned long long>(known));
        } else {
            // A shulker box walled in on all sides legitimately has no faces, so only a result settles it.
            for (auto const mask : {DrawMask, SkipMask}) {
                if (!tessellate(mask)) continue;
                gFaceMask.store(static_cast<int>(mask), std::memory_order_relaxed);
                break;
            }
        }

        auto const last = positions.size();
        if ((last - first) % 4 != 0 || uvs.size() != last) return false;
        for (auto quad = first; quad < last; quad += 4) {
            auto const mapped = mapVertices(
                part,
                cuboid,
                std::span<glm::vec3 const, 4>{positions.data() + quad, 4},
                pos,
                tessellator.mPostTransformOffset.get()
            );
            if (!mapped) return false;
            for (int i = 0; i < 4; ++i) {
                auto const& uv = mapped->uv[i];
                uvs[quad + i]  = {
                    part.atlas.u0 + (part.atlas.u1 - part.atlas.u0) * uv.u,
                    part.atlas.v0 + (part.atlas.v1 - part.atlas.v0) * uv.v
                };
                if (pbr.size() == last) pbr[quad + i] = part.atlas.pbrHandle;
                // Interior faces collapse to a point, which the GPU discards.
                if (!mapped->visible) positions[quad + i] = positions[quad];
            }
        }
    }
    return true;
}

} // namespace bbbe::render
