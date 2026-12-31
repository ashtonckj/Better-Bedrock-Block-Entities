#pragma once

namespace bbbe {

struct Config {
    int  version      = 3;
    bool enabled      = true;
    bool chests       = true; // normal, trapped and copper chests
    bool enderChests  = true;
    bool shulkerBoxes = true;
    bool beds         = true;
    bool bells        = true;
    bool heads        = true; // skeleton, wither skeleton, zombie and creeper
    // false keeps opened containers in the mesh, so lids never move but nothing is ever rebuilt for them.
    bool animations = true;
    // Skips most of the updates of shut chests on the client, where all they do is move the lid.
    bool skipIdleTicks = true;
    // Sub-chunks rebuilt per game tick at most (20 ticks per second), not counting containers that open or close.
    int rebuildsPerTick = 16;
};

} // namespace bbbe
