#pragma once

#include "core/BakeRegistry.h"

#include <vector>

class BaseActorRenderContext;
class BlockSource;
class BlockTessellator;
class Vec3;

namespace bbbe::render {

// Draws block entities that are not part of the terrain at the moment, such as an open chest, with the light, shading
// and material of terrain, the way the game draws blocks that are pushed by a piston. The game's own renderers are
// brighter, so without this everything would change its shade when it starts and stops to move.
//
// It is not terrain. A chunk mesh is built once and cannot move; this is a small mesh of its own for every frame.

// Remembers how the game sets up a tessellator for terrain. Callable from any thread.
void noteTerrainSettings(BlockTessellator const& blocks);

// Notes something to draw at the end of the pass. `position` is where the block of the first part goes. Returns false
// if the game has to draw it.
[[nodiscard]] bool queueMoving(
    BaseActorRenderContext&    context,
    BlockSource&               region,
    std::vector<core::PartPtr> parts,
    Vec3 const&                position
);

// Draws everything noted since the last time, all at once.
void drawMoving(BaseActorRenderContext& context);

} // namespace bbbe::render
