#pragma once

namespace bbbe {

struct Config {
    int  version            = 6;
    bool enabled            = true;
    bool chests             = true; // normal, trapped and copper chests
    bool enderChests        = true;
    bool shulkerBoxes       = true;
    bool beds               = true;
    bool bells              = true;
    bool heads              = true;
    bool signs              = true; // all kinds, with or without text
    bool decoratedPots      = true;
    bool banners            = true; // baked ones do not wave
    bool copperGolemStatues = true;
    // false keeps opened containers in the mesh, so lids never move but nothing is ever rebuilt for them.
    bool animations = true;
    // Skips most client-side updates of baked block entities, where all they do is move lids and the like.
    bool skipIdleTicks = true;
    // Sub-chunks rebuilt per game tick at most (20 ticks per second), not counting containers that open or close.
    int rebuildsPerTick = 16;
};

} // namespace bbbe
