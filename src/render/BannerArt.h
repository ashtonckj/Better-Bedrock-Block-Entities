#pragma once

#include "core/Model.h"

#include <cstdint>
#include <memory>

class BannerBlockActor;

namespace bbbe::render {

// Texture numbers of a banner part, see core::MappedQuad::texture.
inline constexpr std::uint8_t ClothTexture = 0, IllagerTexture = 1;

// The painted cloth of a banner, from the images of the active resource packs. nullptr if something about it is
// unknown.
[[nodiscard]] std::shared_ptr<core::Flag const> paintFlag(BannerBlockActor const& banner);

// Changes whenever the result of paintFlag() would.
[[nodiscard]] std::uint64_t flagVariant(BannerBlockActor const& banner);

// Resource packs changed.
void forgetBannerArt();

} // namespace bbbe::render
