#pragma once

namespace bbbe {

struct Config {
    int  version      = 1;
    bool enabled      = true;
    bool chests       = true; // normal, trapped and copper chests
    bool enderChests  = true;
    bool shulkerBoxes = true;
    // false keeps opened containers in the mesh, so lids never move but nothing is ever rebuilt for them.
    bool animations = true;
    // How long a block entity is still drawn the vanilla way after it was baked, to hide the mesh upload.
    int handoffMs = 250;
    // Sub-chunks rebuilt per game tick at most (20 ticks per second).
    int rebuildsPerTick = 16;
};

} // namespace bbbe
