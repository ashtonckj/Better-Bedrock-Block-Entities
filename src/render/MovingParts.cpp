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
#include "mc/deps/renderer/Camera.h"
#include "mc/deps/renderer/MatrixStack.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"

#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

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
    std::memcpy(
        static_cast<void*>(&blocks.mLightingModelCapabilities),
        settings.lighting.data(),
        settings.lighting.size()
    );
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

struct Moving {
    BlockSource*               region;
    std::vector<core::PartPtr> parts;
    core::Vec3f                position;
    std::size_t                layer;
};

// Main thread: what moves in this pass.
std::vector<Moving> gQueue;
glm::mat4           gWorldMatrix;

// Everything of the game's that is needed for drawing.
struct Means {
    MovingBlockActorRenderer* renderer;
    TerrainSettings           settings;
    mce::ClientTexture const *atlas, *light;
};

std::optional<Means> means(BaseActorRenderContext& context) {
    auto* const renderer = rendererFor<MovingBlockActorRenderer>(BlockActorRendererId::MovingBlock);
    if (!renderer) return std::nullopt;
    auto const  data  = renderer->mAtlasTexture->mClientTexture.get();
    auto const* atlas = data ? &data->mClientTexture.get() : nullptr;
    auto const* light = lightTextureOf(context);
    if (!atlas || !light) return std::nullopt;
    std::lock_guard const guard(gSettingsMutex);
    if (!gSettings) return std::nullopt; // no terrain with a block entity so far
    return Means{renderer, *gSettings, atlas, light};
}

// The same steps as in the game's renderer for moving blocks.
void drawMesh(ScreenContext& screen, Means const& use, std::size_t layer) {
    std::array const textures{use.atlas, use.light};
    auto const       mesh = screen.tessellator.end(Tessellator::UploadMode::Buffered, "bbbe", fieldsFor(use.settings));
    bool const       before = std::exchange(screen.isDrawingMovingBlock, true);
    mesh.renderMesh(
        screen,
        use.renderer->mBlockMaterials[layer],
        gsl::span<mce::ClientTexture const*>{const_cast<mce::ClientTexture const**>(textures.data()), textures.size()},
        0,
        0,
        OffscreenCaptureDescription{},
        nullptr
    );
    screen.isDrawingMovingBlock = before;
}

// Turns the quads from `first` on around, so that they are seen from the other side.
void turnAround(mce::MeshData& mesh, std::size_t first) {
    auto const count = mesh.mPositions->size();
    auto const turn  = [&](auto& values) {
        if (values.size() != count) return; // not in use
        for (auto quad = first; quad + 4 <= count; quad += 4) std::swap(values[quad + 1], values[quad + 3]);
    };
    turn(mesh.mPositions.get());
    turn(mesh.mNormals.get());
    turn(mesh.mTangents.get());
    turn(mesh.mColors.get());
    turn(mesh.mBoneId0s.get());
    for (std::size_t i = 0; i < 3; ++i) turn(mesh.mTextureUVs[i].get());
    turn(mesh.mPBRTextureIndices.get());
    turn(mesh.mMERS.get());
    turn(mesh.mGeoType.get());
}

// One mesh for everything of a layer, as every draw call costs about as much as the mesh of a whole chest.
bool drawLayer(ScreenContext& screen, Means const& use, std::vector<Moving> const& queue, std::size_t layer) {
    constexpr std::size_t MaxVertices = 30000; // indices may be 16 bits wide
    auto&                 tessellator = screen.tessellator;
    auto&                 blocks      = use.renderer->mBlockTessellator;
    bool                  started     = false;
    for (auto const& moving : queue) {
        if (moving.layer != layer) continue;
        if (!std::exchange(started, true)) tessellator.begin({}, mce::PrimitiveMode::QuadList, 0, false);
        TerrainScope const scope(blocks, *moving.region, use.settings);
        auto const&        first = moving.parts.front()->pos;
        for (auto const& part : moving.parts) {
            core::Vec3f const target{
                moving.position.x + static_cast<float>(part->pos.x - first.x),
                moving.position.y + static_cast<float>(part->pos.y - first.y),
                moving.position.z + static_cast<float>(part->pos.z - first.z)
            };
            BlockPos const pos{part->pos.x, part->pos.y, part->pos.z};
            auto const&    block = *static_cast<Block const*>(part->block);
            bool           fine  = emitPart(blocks, tessellator, block, pos, *part, &target);
            // One can look into an open shulker box, and terrain is only drawn from the front.
            if (fine && part->shape.kind == core::ModelKind::ShulkerBox) {
                auto const first = tessellator.mMeshData->mPositions->size();
                fine             = emitPart(blocks, tessellator, block, pos, *part, &target);
                if (fine) turnAround(tessellator.mMeshData.get(), first);
            }
            if (fine) continue;
            // Leaves the tessellator ready for the next one.
            auto const discarded =
                tessellator.end(Tessellator::UploadMode::Never, "bbbe", SupplementaryFieldAutoGenerationMode::None);
            return fail("unexpected mesh data");
        }
        if (tessellator.mMeshData->mPositions->size() < MaxVertices) continue;
        drawMesh(screen, use, layer);
        started = false;
    }
    if (!started) return true;
    if (!tessellator.mMeshData->mPositions->empty()) {
        drawMesh(screen, use, layer);
        return true;
    }
    auto const discarded =
        tessellator.end(Tessellator::UploadMode::Never, "bbbe", SupplementaryFieldAutoGenerationMode::None);
    return true;
}

} // namespace

void noteTerrainSettings(BlockTessellator const& blocks) {
    std::unique_lock const guard(gSettingsMutex, std::try_to_lock);
    if (guard) gSettings = settingsOf(blocks);
}

bool queueMoving(
    BaseActorRenderContext&    context,
    BlockSource&               region,
    std::vector<core::PartPtr> parts,
    Vec3 const&                position
) {
    if (gFailed || parts.empty() || !means(context)) return false;
    auto const* graphics = BlockGraphics::getForBlock(*static_cast<Block const*>(parts.front()->block));
    if (!graphics) return false;
    // The insides of an open shulker box have holes in their texture.
    auto const layer = static_cast<std::size_t>(
        parts.front()->shape.kind == core::ModelKind::ShulkerBox ? BlockRenderLayer::RenderlayerAlphatest
                                                                 : graphics->mRenderLayer
    );
    if (layer >= static_cast<std::size_t>(BlockRenderLayer::RenderlayerCount)) return false;
    if (gQueue.empty()) gWorldMatrix = context.mScreenContext.camera.worldMatrixStack->top()._m.get();
    gQueue.push_back({
        &region,
        std::move(parts),
        {position.x, position.y, position.z},
        layer
    });
    return true;
}

void drawMoving(BaseActorRenderContext& context) {
    if (gQueue.empty()) return;
    auto const queue  = std::exchange(gQueue, {});
    auto const use    = means(context);
    auto&      screen = context.mScreenContext;
    if (!use || screen.tessellator.mTessellating) return;

    // The positions are meant for the matrix that was in use when the game wanted to draw them.
    auto&      matrix = screen.camera.worldMatrixStack->getTop()._m.get();
    auto const before = std::exchange(matrix, gWorldMatrix);
    for (std::size_t layer = 0; layer < static_cast<std::size_t>(BlockRenderLayer::RenderlayerCount); ++layer)
        if (!drawLayer(screen, *use, queue, layer)) break;
    screen.camera.worldMatrixStack->getTop()._m = before;
}

} // namespace bbbe::render
