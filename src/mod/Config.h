#pragma once

namespace bbbe {

struct Config {
    int  version            = 7;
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
    bool pistons            = true; // at rest; moving ones belong to the game or to OptiPiston
    // Draws lids, bells and heads that move with the shading of terrain, so they do not light up.
    bool terrainShade = true;
    // false keeps opened containers in the mesh, so lids never move but nothing is ever rebuilt for them.
    bool animations = true;
    // Skips most client-side updates of baked block entities, where all they do is move lids and the like.
    bool skipIdleTicks = true;
    // Sub-chunks rebuilt per game tick at most (20 ticks per second), not counting containers that open or close.
    int rebuildsPerTick = 16;
};

} // namespace bbbe
