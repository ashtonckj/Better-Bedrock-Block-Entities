#pragma once

#include "mod/Config.h"

#include <string>

namespace bbbe::render {

[[nodiscard]] bool install();
void               uninstall();

void configure(Config const& config);

// Once per client tick: asks the game for the pending sub-chunk rebuilds.
void tick();

// The world is gone.
void reset();

[[nodiscard]] std::string statusText();

} // namespace bbbe::render
