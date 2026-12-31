#pragma once

namespace bbbe {

struct Config {
    int  version      = 2;
    bool enabled      = true;
    bool chests       = true; // normal, trapped and copper chests
    bool enderChests  = true;
    bool shulkerBoxes = true;
    // false keeps opened containers in the mesh, so lids never move but nothing is ever rebuilt for them.
    bool animations = true;
    // Sub-chunks rebuilt per game tick at most (20 ticks per second), not counting containers that open or close.
    int rebuildsPerTick = 16;
};

} // namespace bbbe
