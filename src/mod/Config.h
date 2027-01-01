#pragma once

#include <array>
#include <string_view>

namespace bbbe {

struct Config {
    int  version            = 8;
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
    // false keeps opened containers in the mesh, so lids never move but nothing is ever rebuilt for them.
    bool animations = true;
    // Skips most client-side updates of baked block entities, where all they do is move lids and the like.
    bool skipIdleTicks = true;
    // Sub-chunks rebuilt per game tick at most (20 ticks per second), not counting containers that open or close.
    int rebuildsPerTick = 16;
};

// What /bbbe config can change.
struct Option {
    std::string_view name;
    bool Config::* value;
};

inline constexpr std::array Options{
    Option{"chests",               &Config::chests            },
    Option{"ender_chests",         &Config::enderChests       },
    Option{"shulker_boxes",        &Config::shulkerBoxes      },
    Option{"beds",                 &Config::beds              },
    Option{"bells",                &Config::bells             },
    Option{"heads",                &Config::heads             },
    Option{"signs",                &Config::signs             },
    Option{"decorated_pots",       &Config::decoratedPots     },
    Option{"banners",              &Config::banners           },
    Option{"copper_golem_statues", &Config::copperGolemStatues},
    Option{"pistons",              &Config::pistons           },
    Option{"animations",           &Config::animations        },
};

} // namespace bbbe
