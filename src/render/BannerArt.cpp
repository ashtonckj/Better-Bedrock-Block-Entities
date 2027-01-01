#include "render/BannerArt.h"

#include "core/Banner.h"
#include "mod/BetterBlockEntities.h"

#include "ll/api/io/Logger.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/image/Image.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/deps/nbt/ListTag.h"
#include "mc/resources/ResourcePackManager.h"
#include "mc/world/item/SaveContext.h"
#include "mc/world/item/SaveContextFactory.h"
#include "mc/world/level/block/BannerBlockType.h"
#include "mc/world/level/block/actor/BannerBlockActor.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bbbe::render {

namespace {

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

// The codes in the data of a banner and the images they stand for.
std::unordered_map<std::string, char const*> const PatternImages{
    {"bl",  "square_bottom_left"    },
    {"br",  "square_bottom_right"   },
    {"tl",  "square_top_left"       },
    {"tr",  "square_top_right"      },
    {"bs",  "stripe_bottom"         },
    {"ts",  "stripe_top"            },
    {"ls",  "stripe_left"           },
    {"rs",  "stripe_right"          },
    {"cs",  "stripe_center"         },
    {"ms",  "stripe_middle"         },
    {"drs", "stripe_downright"      },
    {"dls", "stripe_downleft"       },
    {"ss",  "small_stripes"         },
    {"cr",  "cross"                 },
    {"sc",  "straight_cross"        },
    {"bt",  "triangle_bottom"       },
    {"tt",  "triangle_top"          },
    {"bts", "triangles_bottom"      },
    {"tts", "triangles_top"         },
    {"ld",  "diagonal_left"         },
    {"rd",  "diagonal_up_right"     },
    {"lud", "diagonal_up_left"      },
    {"rud", "diagonal_right"        },
    {"mc",  "circle"                },
    {"mr",  "rhombus"               },
    {"vh",  "half_vertical"         },
    {"hh",  "half_horizontal"       },
    {"vhr", "half_vertical_right"   },
    {"hhb", "half_horizontal_bottom"},
    {"bo",  "border"                },
    {"cbo", "curly_border"          },
    {"gra", "gradient"              },
    {"gru", "gradient_up"           },
    {"bri", "bricks"                },
    {"cre", "creeper"               },
    {"sku", "skull"                 },
    {"flo", "flower"                },
    {"moj", "mojang"                },
    {"pig", "piglin"                },
    {"glb", "globe"                 },
    {"flw", "flow"                  },
    {"gus", "guster"                },
};

// In the order of ItemColor, from black to white.
constexpr std::uint32_t Dyes[16]{
    0x1D1D21,
    0xB02E26,
    0x5E7C16,
    0x835432,
    0x3C44AA,
    0x8932B8,
    0x169C9C,
    0x9D9D97,
    0x474F52,
    0xF38BAA,
    0x80C71F,
    0xFED83D,
    0x3AB3DA,
    0xC74EBD,
    0xF9801D,
    0xF9FFFE
};

core::Tint dye(int color) {
    auto const rgb = Dyes[static_cast<std::size_t>(color) & 15];
    return {
        static_cast<float>(rgb >> 16 & 255) / 255,
        static_cast<float>(rgb >> 8 & 255) / 255,
        static_cast<float>(rgb & 255) / 255
    };
}

struct Pixel {
    std::uint8_t r{}, g{}, b{}, a{255};
};

// The 40 by 40 pixels of cloth, front and back, out of an image that is laid out for 64 by 64.
std::optional<std::vector<Pixel>> loadCloth(std::string const& name, bool upsideDown) {
    auto client = ll::service::getClientInstance();
    if (!client) return std::nullopt;
    std::string const path     = "textures/entity/banner/banner_" + name;
    auto const        image    = client->getResourcePackManager().loadTexture(ResourceLocation{Core::PathView{path}});
    std::size_t const channels = image.imageFormat == mce::ImageFormat::RGBA8Unorm ? 4
                               : image.imageFormat == mce::ImageFormat::RGB8Unorm  ? 3
                                                                                   : 0;
    std::size_t const width = image.mWidth, height = image.mHeight, scale = width / 64;
    if (channels == 0 || scale == 0 || height < 41 * scale || image.mImageBytes.size() < width * height * channels) {
        logger().warn(
            "Unable to use the banner image {}: {}x{}, format {}, {} bytes",
            path,
            width,
            height,
            static_cast<int>(image.imageFormat),
            image.mImageBytes.size()
        );
        return std::nullopt;
    }
    auto const*        bytes = reinterpret_cast<std::uint8_t const*>(image.mImageBytes.data());
    std::vector<Pixel> cloth;
    for (int y = 0; y < core::FlagHeight; ++y)
        for (int x = 0; x < core::FlagWidth * 2; ++x) {
            // One column for the edge comes before the front and another one before the back.
            auto const  column  = static_cast<std::size_t>(x < core::FlagWidth ? x + 1 : x + 2) * scale + scale / 2;
            auto const  fromTop = static_cast<std::size_t>(y + 1) * scale + scale / 2;
            auto const  row     = upsideDown ? height - 1 - fromTop : fromTop;
            auto const* p       = bytes + (row * width + column) * channels;
            cloth.push_back({p[0], p[1], p[2], channels == 4 ? p[3] : std::uint8_t{255}});
        }
    return cloth;
}

std::map<std::string, std::optional<core::FlagPattern>> gPatterns;
std::optional<std::vector<Pixel>>                       gPlain;
bool                                                    gUpsideDown{};

// Most banners look like another one, and painting takes a moment.
std::unordered_map<std::uint64_t, std::shared_ptr<core::Flag const>> gFinished;

core::FlagPattern const* patternFor(std::string const& code) {
    if (auto const it = gPatterns.find(code); it != gPatterns.end()) return it->second ? &*it->second : nullptr;
    auto&      result = gPatterns[code];
    auto const image  = PatternImages.find(code);
    if (image == PatternImages.end()) {
        logger().warn("Staying vanilla: unknown banner pattern {}", code);
        return nullptr;
    }
    if (!gPlain) {
        // The files differ in which row comes first. One pattern whose place is in its name tells what arrives here.
        gUpsideDown       = false;
        long long   upper = 0, lower = 0;
        auto const  stripe = loadCloth("stripe_bottom", false);
        std::size_t half   = core::FlagWidth * core::FlagHeight;
        for (std::size_t i = 0; stripe && i < stripe->size(); ++i) (i < half ? upper : lower) += (*stripe)[i].a;
        gUpsideDown = upper > lower;
        gPlain      = loadCloth("base", gUpsideDown);
    }
    auto const cloth = loadCloth(image->second, gUpsideDown);
    if (!gPlain || !cloth) return nullptr;

    core::FlagPattern pattern;
    float             painted = 0, plain = 0;
    auto const        light = [](Pixel const& p) { return static_cast<float>(p.r + p.g + p.b); };
    for (std::size_t i = 0; i < pattern.cover.size(); ++i) {
        pattern.cover[i] = (*cloth)[i].a;
        if ((*cloth)[i].a <= 128) continue;
        painted += light((*cloth)[i]);
        plain   += light((*gPlain)[i]);
    }
    if (plain > 0) pattern.brightness = std::clamp(painted / plain, 0.5f, 1.5f);
    result = pattern;
    return &*result;
}

} // namespace

std::uint64_t flagVariant(BannerBlockActor const& banner) {
    auto hash      = static_cast<std::uint64_t>(banner.mBaseColor) * 2 + static_cast<std::uint64_t>(banner.mBannerType);
    auto const mix = [&](std::uint64_t value) { hash = (hash ^ value) * 0x9E3779B97F4A7C15ull + 1; };
    for (auto const pattern : banner.mPatterns.get()) mix(pattern);
    for (auto const color : banner.mColors.get()) mix(color + 256u);
    return hash;
}

std::shared_ptr<core::Flag const> paintFlag(BannerBlockActor const& banner) {
    auto const variant = flagVariant(banner);
    if (auto const it = gFinished.find(variant); it != gFinished.end()) return it->second;

    auto flag = std::make_shared<core::Flag>();
    if (banner.mBannerType == BannerBlockType::IllagerCaptain) {
        flag->texture = IllagerTexture;
        flag->pieces  = core::cutFlag({}, {});
    } else {
        auto const                   base = dye(banner.mBaseColor);
        std::vector<core::FlagLayer> layers;
        if (!banner.mPatterns->empty()) {
            // In memory patterns are numbers whose meaning depends on the game version; when saved they are codes.
            CompoundTag data;
            banner.save(data, *SaveContextFactory::createCloneSaveContext());
            if (!data.contains("Patterns")) return nullptr;
            for (auto const& entry : data["Patterns"].get<ListTag>()) {
                auto const& layer   = static_cast<CompoundTag const&>(*entry);
                auto const* pattern = patternFor(static_cast<std::string const&>(layer["Pattern"].get<StringTag>()));
                if (!pattern) return nullptr;
                layers.push_back({pattern, dye(static_cast<int>(layer["Color"].get<IntTag>()))});
            }
        }
        flag->pieces = core::cutFlag(base, layers);
    }
    if (gFinished.size() > 2000) gFinished.clear();
    gFinished.emplace(variant, flag);
    return flag;
}

void forgetBannerArt() {
    gPatterns.clear();
    gPlain.reset();
    gFinished.clear();
}

} // namespace bbbe::render
