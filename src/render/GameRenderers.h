#pragma once

#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/renderer/blockactor/BlockActorRenderDispatcher.h"
#include "mc/client/renderer/blockactor/BlockActorRenderer.h"
#include "mc/client/renderer/game/LevelRenderer.h"

namespace bbbe::render {

// The game's own renderer for a kind of block entity, or nullptr outside of a world.
template <class Renderer>
Renderer* rendererFor(BlockActorRendererId id) {
    auto  client = ll::service::getClientInstance();
    auto* level  = client ? client->getLevelRenderer() : nullptr;
    return level ? static_cast<Renderer*>(level->mBlockEntityRenderDispatcher.mRenderers.get()[id].get()) : nullptr;
}

} // namespace bbbe::render
