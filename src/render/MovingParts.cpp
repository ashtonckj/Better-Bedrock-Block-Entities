#include "render/MovingParts.h"

#include "mod/BetterBlockEntities.h"
#include "render/Emitter.h"
#include "render/GameRenderers.h"

#include "ll/api/io/Logger.h"
#include "mc/client/game/IClientInstance.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/SupplementaryFieldAutoGenerationMode.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/blockactor/MovingBlockActorRenderer.h"
#include "mc/client/renderer/ptexture/LightTexture.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/Mesh.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/deps/minecraft_renderer/resources/OffscreenCaptureDescription.h"
#include "mc/deps/minecraft_renderer/resources/ServerTexture.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

namespace bbbe::render {

namespace {

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

// What the graphics mode can do. The headers declare this type without its contents, so assigning it would copy next to
// nothing. Byte 4 asks for normals and tangents and byte 6 for the materials of Vibrant Visuals.
using Capabilities = std::array<std::byte, sizeof(BlockTessellator::mLightingModelCapabilities)>;
static_assert(sizeof(Capabilities) == 8);
constexpr std::size_t NeedsNormals = 4;

Capabilities capabilitiesOf(BlockTessellator const& blocks) {
    Capabilities result;
    std::memcpy(result.data(), &blocks.mLightingModelCapabilities, result.size());
    return result;
}

// The fields of BlockTessellator that decide how a block looks.
struct TerrainSettings {
    bool                normals{}, newFormat{}, occluder{}, region{}, ambientOcclusion{};
    BakedBlockLightType light{};
    int                 layer{};
    Capabilities        lighting{};
};

std::mutex                     gSettingsMutex;
std::optional<TerrainSettings> gSettings;
bool                           gFailed{}; // main thread

TerrainSettings settingsOf(BlockTessellator const& blocks) {
    return {
        blocks.mUseNormals,
        blocks.mSupportsNewVertexFormat,
        blocks.mUseOccluder,
        blocks._tmpUseRegion,
        blocks.mApplyAmbientOcclusion,
        blocks.mBakedLighting,
        blocks.mRenderingLayer,
        capabilitiesOf(blocks)
    };
}

void apply(BlockTessellator& blocks, TerrainSettings const& settings) {
    blocks.mUseNormals              = settings.normals;
    blocks.mSupportsNewVertexFormat = settings.newFormat;
    blocks.mUseOccluder             = settings.occluder;
    blocks._tmpUseRegion            = settings.region;
    blocks.mApplyAmbientOcclusion   = settings.ambientOcclusion;
    blocks.mBakedLighting           = settings.light;
    blocks.mRenderingLayer          = settings.layer;
    std::memcpy(&blocks.mLightingModelCapabilities, settings.lighting.data(), settings.lighting.size());
}

// Lets the tessellator of the game's renderer for moving blocks work as if it built terrain.
class TerrainScope {
public:
    TerrainScope(BlockTessellator& blocks, BlockSource& region, TerrainSettings const& settings)
    : mBlocks(blocks),
      mBefore(settingsOf(blocks)),
      mRegion(blocks.mRegion),
      mCached(blocks.mUseCachedCalculation) {
        apply(blocks, settings);
        blocks.mRegion               = &region;
        blocks.mUseCachedCalculation = false; // that is only valid around the block a chunk mesher works on
    }
    ~TerrainScope() {
        apply(mBlocks, mBefore);
        mBlocks.mRegion               = mRegion;
        mBlocks.mUseCachedCalculation = mCached;
    }
    TerrainScope(TerrainScope const&)            = delete;
    TerrainScope& operator=(TerrainScope const&) = delete;

private:
    BlockTessellator& mBlocks;
    TerrainSettings   mBefore;
    BlockSource*      mRegion;
    bool              mCached;
};

// The shaders of terrain need normals and tangents if the graphics mode has materials, as Vibrant Visuals does. Besides
// the game moves texture coordinates a little towards the middle of their pixel, without which seams show up.
SupplementaryFieldAutoGenerationMode fieldsFor(TerrainSettings const& settings) {
    auto const normals = settings.lighting[NeedsNormals] != std::byte{0}
                           ? SupplementaryFieldAutoGenerationMode::NormalsAndTangents
                           : SupplementaryFieldAutoGenerationMode::None;
    return static_cast<SupplementaryFieldAutoGenerationMode>(
        static_cast<unsigned short>(normals) | static_cast<unsigned short>(SupplementaryFieldAutoGenerationMode::UVBias)
    );
}

// The light texture as the game's renderer for moving blocks passes it on.
mce::ClientTexture const* lightTextureOf(BaseActorRenderContext& context) {
    auto const* const light = context.mClientInstance.getLightTexture();
    if (!light) return nullptr;
    mce::ClientTexture const* texture{};
    std::memcpy(&texture, &light->mUnk815074, sizeof(texture));
    return texture;
}

bool fail(std::string_view reason) {
    gFailed = true;
    logger().warn("Moving block entities keep the shade the game gives them: {}", reason);
    return false;
}

} // namespace

void noteTerrainSettings(BlockTessellator const& blocks) {
    std::unique_lock const guard(gSettingsMutex, std::try_to_lock);
    if (guard) gSettings = settingsOf(blocks);
}

bool drawLikeTerrain(
    BaseActorRenderContext&        context,
    BlockSource&                   region,
    std::span<core::PartPtr const> parts,
    Vec3 const&                    position
) {
    if (gFailed || parts.empty()) return false;
    auto* const renderer = rendererFor<MovingBlockActorRenderer>(BlockActorRendererId::MovingBlock);
    if (!renderer) return false;
    std::optional<TerrainSettings> settings;
    {
        std::lock_guard const guard(gSettingsMutex);
        settings = gSettings;
    }
    if (!settings) return false; // no terrain with a block entity so far

    auto&       screen      = context.mScreenContext;
    auto&       tessellator = screen.tessellator;
    auto const* block       = static_cast<Block const*>(parts.front()->block);
    auto const* graphics    = BlockGraphics::getForBlock(*block);
    if (!graphics || tessellator.mTessellating) return false;
    // The insides of an open shulker box have holes in their texture.
    BlockRenderLayer const blockLayer = parts.front()->shape.kind == core::ModelKind::ShulkerBox
                                          ? BlockRenderLayer::RenderlayerAlphatest
                                          : graphics->mRenderLayer;
    auto const             layer      = static_cast<std::size_t>(blockLayer);
    if (layer >= static_cast<std::size_t>(BlockRenderLayer::RenderlayerCount)) return false;
    auto const& material = renderer->mBlockMaterials[layer];
    auto const  data     = renderer->mAtlasTexture->mClientTexture.get();
    auto const* atlas    = data ? &data->mClientTexture.get() : nullptr;
    auto const* light    = lightTextureOf(context);
    if (!atlas || !light) return false;

    tessellator.begin({}, mce::PrimitiveMode::QuadList, 0, false);
    bool complete = true;
    {
        auto&              blocks = renderer->mBlockTessellator;
        TerrainScope const scope(blocks, region, *settings);
        auto const&        first = parts.front()->pos;
        for (auto const& part : parts) {
            core::Vec3f const target{
                position.x + static_cast<float>(part->pos.x - first.x),
                position.y + static_cast<float>(part->pos.y - first.y),
                position.z + static_cast<float>(part->pos.z - first.z)
            };
            BlockPos const pos{part->pos.x, part->pos.y, part->pos.z};
            complete =
                complete && emitPart(blocks, tessellator, *static_cast<Block const*>(part->block), pos, *part, &target);
        }
    }
    if (!complete || tessellator.mMeshData->mPositions->empty()) {
        // Leaves the tessellator ready for the next one.
        auto const discarded =
            tessellator.end(Tessellator::UploadMode::Never, "bbbe", SupplementaryFieldAutoGenerationMode::None);
        return complete || fail("unexpected mesh data");
    }
    static bool reported = false;
    if (!std::exchange(reported, true)) {
        auto const& data = tessellator.mMeshData.get();
        logger().info(
            "Moving block entities: {} vertices, {} normals, {} materials, {} lights, fields {}",
            data.mPositions->size(),
            data.mNormals->size(),
            data.mPBRTextureIndices->size(),
            data.mTextureUVs[1]->size(),
            static_cast<int>(fieldsFor(*settings))
        );
    }
    // The same steps as in the game's renderer for moving blocks.
    std::array const textures{atlas, light};
    auto const       mesh   = tessellator.end(Tessellator::UploadMode::Buffered, "bbbe", fieldsFor(*settings));
    bool const       before = std::exchange(screen.isDrawingMovingBlock, true);
    mesh.renderMesh(
        screen,
        material,
        gsl::span<mce::ClientTexture const*>{const_cast<mce::ClientTexture const**>(textures.data()), textures.size()},
        0,
        0,
        OffscreenCaptureDescription{},
        nullptr
    );
    screen.isDrawingMovingBlock = before;
    return true;
}

} // namespace bbbe::render
