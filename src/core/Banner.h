#pragma once

#include "core/Model.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Banners are cloth with patterns painted over each other. The mesher can neither blend nor repeat a face, so the
// colors are mixed here, and the cloth is cut into rectangles of one color each.

namespace bbbe::core {

inline constexpr int FlagWidth = 20, FlagHeight = 40;

// One pattern: how much it covers of every pixel, 0 to 255. The front is on the left, the back next to it, both as in
// the texture, which means as seen from that side.
struct FlagPattern {
    std::array<std::uint8_t, FlagWidth * 2 * FlagHeight> cover{};
    float                                                brightness{1}; // compared to plain cloth
};

struct FlagLayer {
    FlagPattern const* pattern{};
    Tint               color;
};

[[nodiscard]] std::vector<FlagPiece> cutFlag(Tint base, std::span<FlagLayer const> layers);

} // namespace bbbe::core
