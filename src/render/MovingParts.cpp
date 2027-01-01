#include "render/MovingParts.h"

#include "mod/BetterBlockEntities.h"
#include "render/Emitter.h"
#include "render/GameRenderers.h"

#include "ll/api/io/Logger.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/blockactor/MovingBlockActorRenderer.h"
#include "mc/common/client/renderer/helpers/MeshHelpers.h"
#include "mc/deps/minecraft_renderer/renderer/Mesh.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/deps/minecraft_renderer/resources/OffscreenCaptureDescription.h"
#include "mc/deps/minecraft_renderer/resources/ServerTexture.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"

#include <mutex>
#include <optional>

namespace bbbe::render {

namespace {

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

// The fields of BlockTessellator that decide how a block looks.
struct TerrainSettings {
    bool                                              normals{}, newFormat{}, occluder{}, region{}, ambientOcclusion{};
    BakedBlockLightType                               light{};
    int                                               layer{};
    mce::framebuilder::FrameLightingModelCapabilities lighting{};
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
        blocks.mLightingModelCapabilities.get()
    };
}

void apply(BlockTessellator& blocks, TerrainSettings const& settings) {
    blocks.mUseNormals                      = settings.normals;
    blocks.mSupportsNewVertexFormat         = settings.newFormat;
    blocks.mUseOccluder                     = settings.occluder;
    blocks._tmpUseRegion                    = settings.region;
    blocks.mApplyAmbientOcclusion           = settings.ambientOcclusion;
    blocks.mBakedLighting                   = settings.light;
    blocks.mRenderingLayer                  = settings.layer;
    blocks.mLightingModelCapabilities.get() = settings.lighting;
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
    std::variant<std::monostate, mce::TexturePtr, mce::ClientTexture, mce::ServerTexture> const texture{
        renderer->mAtlasTexture.get()
    };
    MeshHelpers::renderMeshImmediately(screen, tessellator, material, texture, OffscreenCaptureDescription{});
    return true;
}

} // namespace bbbe::render
