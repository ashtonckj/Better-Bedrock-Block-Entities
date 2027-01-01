#pragma once

#include "core/BakeRegistry.h"

class Block;
class BlockPos;
class BlockTessellator;
class Tessellator;

namespace bbbe::render {

// Adds a part to the chunk mesh being built. The game's own cube tessellation provides position, light, ambient
// occlusion and vertex format; only the texture coordinates are replaced. Returns false if its output was not as
// expected, in which case the mesh must be rebuilt without the part.
[[nodiscard]] bool emitPart(
    BlockTessellator& blocks,
    Tessellator&      tessellator,
    Block const&      block,
    BlockPos const&   pos,
    core::Part const& part
);

} // namespace bbbe::render
