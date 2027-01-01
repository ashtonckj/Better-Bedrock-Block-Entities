#include "render/ModelWatch.h"

#include "mod/BetterBlockEntities.h"
#include "render/GameRenderers.h"

#include "ll/api/io/Logger.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/model/geom/ModelPart.h"
#include "mc/client/model/models/BellModel.h"
#include "mc/client/model/models/HangingSignModel.h"
#include "mc/client/model/models/SignModel.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/blockactor/BellBlockActorRenderer.h"
#include "mc/client/renderer/blockactor/BlockActorRenderData.h"
#include "mc/client/renderer/blockactor/HangingSignRenderer.h"
#include "mc/client/renderer/blockactor/SignRenderer.h"
#include "mc/deps/renderer/Camera.h"
#include "mc/deps/renderer/MatrixStack.h"
#include "mc/world/level/block/Block.h"

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace bbbe::render {

namespace {

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

// The function table of Model has 33 functions, of which number 27 is render(ScreenContext&). Before that one comes
// render(ScreenContext&, Actor&, ...), which some models are drawn with.
constexpr std::size_t TableSize      = 33;
constexpr std::size_t PoseRenderSlot = 26;
constexpr std::size_t RenderSlot     = 27;

using RenderFunction     = void (*)(Model*, ScreenContext&);
using PoseRenderFunction = void (*)(Model*, ScreenContext&, Actor&, float, float, float, float, float, float);

struct Table {
    // The entry before the first function belongs to the table as well.
    std::array<void*, TableSize + 1> entries{};

    void** functions() { return entries.data() + 1; }

    void copy(void** original, RenderFunction render) {
        for (std::size_t i = 0; i <= TableSize; ++i) entries[i] = original[static_cast<std::ptrdiff_t>(i) - 1];
        functions()[RenderSlot] = reinterpret_cast<void*>(render);
    }
};

template <class M>
void*** tablePointer(M& model) {
    return reinterpret_cast<void***>(&model);
}

enum class State { Unknown, Ready, Unusable };

// A model that overrides only render() and the destructor, as both sign models do, must match a model that does not
// override render() everywhere else. That settles that slot and size are right in this version of the game.
State gTables{State::Unknown};

bool overridesOnlyRender(void** functions, void** reference) {
    for (std::size_t i = 1; i < TableSize; ++i)
        if ((functions[i] == reference[i]) == (i == RenderSlot)) return false;
    return true;
}

SignModel* signModel() {
    auto* renderer = rendererFor<SignRenderer>(BlockActorRendererId::Sign);
    return renderer ? &renderer->mSignModel.get() : nullptr;
}

HangingSignModel* hangingSignModel() {
    auto* renderer = rendererFor<HangingSignRenderer>(BlockActorRendererId::HangingSign);
    return renderer ? &renderer->mHangingSignModel.get() : nullptr;
}

bool areTablesKnown() {
    if (gTables != State::Unknown) return gTables == State::Ready;
    auto* sign    = signModel();
    auto* hanging = hangingSignModel();
    auto* bell    = rendererFor<BellBlockActorRenderer>(BlockActorRendererId::Bell);
    if (!sign || !hanging || !bell) return false; // not in a world yet
    auto** const reference = *tablePointer(bell->mBell.get());
    gTables =
        overridesOnlyRender(*tablePointer(*sign), reference) && overridesOnlyRender(*tablePointer(*hanging), reference)
            ? State::Ready
            : State::Unusable;
    if (gTables == State::Unusable) logger().warn("The models of this game version are built differently");
    return gTables == State::Ready;
}

// ---- hiding ----

std::size_t gHidden{}, gSkipped{};
bool        gHidingFailed{};

void skipRender(Model*, ScreenContext&) { ++gSkipped; }

// ---- measuring ----

std::unordered_map<Block const*, core::Placement> gPlacements;
std::unordered_map<Block const*, int>             gMisses; // draws that did not reach render()
constexpr int                                     MaxMisses = 8;

bool                     gMeasuring{}; // one renderer may use another one, but there is only one of all this
RenderFunction           gOriginalRender{};
PoseRenderFunction       gOriginalPoseRender{};
std::optional<glm::mat4> gSeen;
ModelPart const*         gWatchedPart{};
std::optional<glm::mat4> gPartSeen;
float                    gPartScale{};

glm::mat4 worldMatrix(ScreenContext& context) { return context.camera.worldMatrixStack->top()._m.get(); }

void noteRender(Model* model, ScreenContext& context) {
    if (!gSeen) gSeen = worldMatrix(context);
    gOriginalRender(model, context);
}

void notePoseRender(
    Model*         model,
    ScreenContext& context,
    Actor&         actor,
    float          time,
    float          r,
    float          bob,
    float          yRot,
    float          xRot,
    float          scale
) {
    if (!gSeen) gSeen = worldMatrix(context);
    gOriginalPoseRender(model, context, actor, time, r, bob, yRot, xRot, scale);
}

} // namespace

bool canHideBoards() {
    if (gHidingFailed || !areTablesKnown()) return false;
    // The game may draw the model in a way that does not go through the table.
    if (gHidden >= 64 && gSkipped == 0) {
        gHidingFailed = true;
        logger().warn("Hiding the board of a sign has no effect; signs with text stay vanilla");
    }
    return !gHidingFailed;
}

HiddenBoard::HiddenBoard(bool hangingSign) {
    if (!canHideBoards()) return;
    if (hangingSign) {
        if (auto* model = hangingSignModel()) mModel = tablePointer(*model);
    } else if (auto* model = signModel()) {
        mModel = tablePointer(*model);
    }
    if (!mModel) return;
    static Table tables[2];
    auto&        table = tables[hangingSign];
    mTable             = *mModel;
    table.copy(mTable, &skipRender);
    *mModel = table.functions();
    ++gHidden;
}

HiddenBoard::~HiddenBoard() {
    if (mModel) *mModel = mTable;
}

Measured placementState(Block const& block) {
    if (gPlacements.contains(&block)) return Measured::Yes;
    auto const misses = gMisses.find(&block);
    bool const failed = gTables == State::Unusable || (misses != gMisses.end() && misses->second >= MaxMisses);
    return failed ? Measured::Impossible : Measured::NotYet;
}

core::Placement const* placementOf(Block const& block) {
    auto const it = gPlacements.find(&block);
    return it != gPlacements.end() ? &it->second : nullptr;
}

void forgetPlacements() {
    gPlacements.clear();
    gMisses.clear();
}

void notePart(ModelPart const& part, Matrix const& matrix, float scale) {
    if (gWatchedPart != &part || gPartSeen) return;
    gPartSeen  = matrix._m.get();
    gPartScale = scale;
}

bool Measurement::start(
    ModelPart const*        part,
    BaseActorRenderContext& context,
    Block const&            block,
    Vec3 const&             position
) {
    if (gMeasuring || !areTablesKnown() || placementState(block) != Measured::NotYet) return false;
    mBlock             = &block;
    auto const inverse = glm::inverse(worldMatrix(context.mScreenContext));
    std::memcpy(mInverseBase, glm::value_ptr(inverse), sizeof(mInverseBase));
    mPosition[0] = position.x;
    mPosition[1] = position.y;
    mPosition[2] = position.z;
    gMeasuring   = true;
    gSeen.reset();
    gPartSeen.reset();
    gWatchedPart = part;
    return true;
}

Measurement::Measurement(
    Model&                  model,
    ModelPart const*        part,
    BaseActorRenderContext& context,
    BlockActorRenderData&   data
) {
    auto*** const pointer = tablePointer(model);
    if ((*pointer)[RenderSlot] == reinterpret_cast<void*>(&skipRender)) return; // only its text is being drawn
    if (!start(part, context, data.block, data.renderPosition)) return;

    static Table table;
    mModel              = pointer;
    mTable              = *pointer;
    gOriginalRender     = reinterpret_cast<RenderFunction>(mTable[RenderSlot]);
    gOriginalPoseRender = reinterpret_cast<PoseRenderFunction>(mTable[PoseRenderSlot]);
    table.copy(mTable, &noteRender);
    table.functions()[PoseRenderSlot] = reinterpret_cast<void*>(&notePoseRender);
    *mModel                           = table.functions();
}

Measurement::Measurement(
    ModelPart const*        part,
    BaseActorRenderContext& context,
    Block const&            block,
    Vec3 const&             position
) {
    start(part, context, block, position);
}

Measurement::~Measurement() {
    if (!mBlock) return;
    if (mModel) *mModel = mTable;
    gMeasuring              = false;
    ModelPart const* part   = std::exchange(gWatchedPart, nullptr);
    bool const       byPart = gPartSeen.has_value();
    if (!gSeen && !byPart) {
        if (++gMisses[mBlock] == MaxMisses)
            logger().warn("Unable to measure how the game places {}, using built-in values", mBlock->getTypeName());
        return;
    }
    glm::mat4 base;
    std::memcpy(glm::value_ptr(base), mInverseBase, sizeof(mInverseBase));
    glm::mat4 const local = base * (byPart ? *gPartSeen : *gSeen);

    // Columns are the axes of the model and its origin. The game's models are in pixels or in blocks.
    float const     length = glm::length(glm::vec3{local[0]});
    float const     unit   = length > 0.2f ? 1.0f / 16 : 1.0f;
    core::Placement placement;
    bool            sane = std::isfinite(length) && length * unit * 16 > 0.2f && length * unit * 16 < 3;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) placement.m[row][column] = local[column][row] * unit;
        placement.m[row][3] = local[3][row] - mPosition[row];
        if (byPart) { // from the pivot of the part back to that of the model
            auto const& m        = placement.m[row];
            auto const& pivot    = part->mPos.get();
            placement.m[row][3] -= m[0] * pivot.x + m[1] * pivot.y + m[2] * pivot.z;
        }
        sane = sane && std::abs(placement.m[row][3]) < 3;
    }
    if (gPlacements.size() < 24) {
        auto const& m = placement.m;
        logger().info(
            "Placement of {} ({}){}: scale {:.4f}, origin {:.4f} {:.4f} {:.4f}, front {:.3f} {:.3f} {:.3f}{}",
            mBlock->getTypeName(),
            mBlock->getData(),
            byPart ? fmt::format(" by part, unit {:.4f}", gPartScale) : "",
            length * unit * 16,
            m[0][3],
            m[1][3],
            m[2][3],
            m[0][2] * 16,
            m[1][2] * 16,
            m[2][2] * 16,
            sane ? "" : " - ignored"
        );
    }
    if (!sane) {
        ++gMisses[mBlock];
        return;
    }
    gPlacements.emplace(mBlock, placement);
}

} // namespace bbbe::render
