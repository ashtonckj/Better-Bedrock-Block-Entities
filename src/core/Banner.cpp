#include "core/Banner.h"

#include <algorithm>
#include <cmath>

namespace bbbe::core {

namespace {

// More rectangles than this per banner are not worth the detail.
constexpr std::size_t PieceLimit = 300;

Tint rounded(Tint const& c, float levels) {
    auto const channel = [&](float v) { return std::round(std::clamp(v, 0.0f, 1.0f) * levels) / levels; };
    return {channel(c.r), channel(c.g), channel(c.b)};
}

std::vector<FlagPiece> cut(std::vector<Tint> const& pixels, float levels) {
    std::vector<FlagPiece> pieces;
    for (int const side : {0, 1}) {
        std::vector<Tint> colors(static_cast<std::size_t>(FlagWidth * FlagHeight));
        std::vector<bool> used(colors.size());
        auto const        at = [](int x, int y) { return static_cast<std::size_t>(y * FlagWidth + x); };
        for (int y = 0; y < FlagHeight; ++y)
            for (int x = 0; x < FlagWidth; ++x)
                colors[at(x, y)] =
                    rounded(pixels[static_cast<std::size_t>(y * FlagWidth * 2 + side * FlagWidth + x)], levels);
        for (int y = 0; y < FlagHeight; ++y)
            for (int x = 0; x < FlagWidth; ++x) {
                if (used[at(x, y)]) continue;
                auto const color = colors[at(x, y)];
                auto const fits  = [&](int i, int j) { return !used[at(i, j)] && colors[at(i, j)] == color; };
                int        right = x + 1, bottom = y + 1;
                while (right < FlagWidth && fits(right, y)) ++right;
                auto const rowFits = [&] {
                    for (int i = x; i < right; ++i)
                        if (!fits(i, bottom)) return false;
                    return true;
                };
                while (bottom < FlagHeight && rowFits()) ++bottom;
                for (int j = y; j < bottom; ++j)
                    for (int i = x; i < right; ++i) used[at(i, j)] = true;
                pieces.push_back(
                    {static_cast<std::uint8_t>(x),
                     static_cast<std::uint8_t>(y),
                     static_cast<std::uint8_t>(right - x),
                     static_cast<std::uint8_t>(bottom - y),
                     side == 1,
                     color}
                );
            }
    }
    return pieces;
}

} // namespace

std::vector<FlagPiece> cutFlag(Tint base, std::span<FlagLayer const> layers) {
    std::vector<Tint> pixels(static_cast<std::size_t>(FlagWidth * 2 * FlagHeight), base);
    for (auto const& layer : layers)
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            float const cover  = static_cast<float>(layer.pattern->cover[i]) / 255;
            float const shine  = layer.pattern->brightness;
            auto&       p      = pixels[i];
            p.r               += (layer.color.r * shine - p.r) * cover;
            p.g               += (layer.color.g * shine - p.g) * cover;
            p.b               += (layer.color.b * shine - p.b) * cover;
        }
    std::vector<FlagPiece> pieces;
    for (float const levels : {63.0f, 31.0f, 15.0f, 7.0f, 4.0f}) {
        pieces = cut(pixels, levels);
        if (pieces.size() <= PieceLimit) break;
    }
    return pieces;
}

} // namespace bbbe::core
