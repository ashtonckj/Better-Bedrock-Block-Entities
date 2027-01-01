#include "render/SignBoard.h"

#include "mod/BetterBlockEntities.h"
#include "render/GameRenderers.h"

#include "ll/api/io/Logger.h"
#include "mc/client/model/models/BellModel.h"
#include "mc/client/model/models/HangingSignModel.h"
#include "mc/client/model/models/SignModel.h"
#include "mc/client/renderer/blockactor/BellBlockActorRenderer.h"
#include "mc/client/renderer/blockactor/HangingSignRenderer.h"
#include "mc/client/renderer/blockactor/SignRenderer.h"

#include <array>
#include <cstddef>

namespace bbbe::render {

namespace {

// The function table of Model: 33 functions, of which number 27 is render(ScreenContext&). A model that overrides only
// that one and the destructor, as both sign models do, must match a model that does not override it everywhere else.
constexpr std::size_t TableSize  = 33;
constexpr std::size_t RenderSlot = 27;

struct Table {
    // The entry before the first function belongs to the table as well.
    std::array<void*, TableSize + 1> entries{};

    void** functions() { return entries.data() + 1; }
};

enum class State { Unknown, Ready, Unusable };

State       gState{State::Unknown};
Table       gSignTable, gHangingTable;
std::size_t gHidden{}, gSkipped{};

void skipRender(void*, void*) { ++gSkipped; }

template <class M>
void*** tablePointer(M& model) {
    return reinterpret_cast<void***>(&model);
}

bool copyTable(void** original, void** reference, Table& copy) {
    for (std::size_t i = 1; i < TableSize; ++i)
        if ((original[i] == reference[i]) == (i == RenderSlot)) return false;
    for (std::size_t i = 0; i <= TableSize; ++i) copy.entries[i] = original[static_cast<std::ptrdiff_t>(i) - 1];
    copy.functions()[RenderSlot] = reinterpret_cast<void*>(&skipRender);
    return true;
}

void giveUp(char const* why) {
    gState = State::Unusable;
    BetterBlockEntities::getInstance().getSelf().getLogger().warn("Signs with text stay vanilla: {}", why);
}

void prepare() {
    auto* sign    = rendererFor<SignRenderer>(BlockActorRendererId::Sign);
    auto* hanging = rendererFor<HangingSignRenderer>(BlockActorRendererId::HangingSign);
    auto* bell    = rendererFor<BellBlockActorRenderer>(BlockActorRendererId::Bell);
    if (!sign || !hanging || !bell) return; // not in a world yet
    auto** const reference = *tablePointer(bell->mBell.get());
    if (copyTable(*tablePointer(sign->mSignModel.get()), reference, gSignTable)
        && copyTable(*tablePointer(hanging->mHangingSignModel.get()), reference, gHangingTable))
        gState = State::Ready;
    else giveUp("the sign models of this game version are different");
}

} // namespace

bool canHideBoards() {
    if (gState == State::Unknown) prepare();
    // The game may draw the model in a way that does not go through the table.
    if (gState == State::Ready && gHidden >= 64 && gSkipped == 0) giveUp("hiding the board has no effect");
    return gState == State::Ready;
}

HiddenBoard::HiddenBoard(bool hangingSign) {
    if (!canHideBoards()) return;
    if (hangingSign) {
        auto* renderer = rendererFor<HangingSignRenderer>(BlockActorRendererId::HangingSign);
        if (renderer) mModel = tablePointer(renderer->mHangingSignModel.get());
    } else {
        auto* renderer = rendererFor<SignRenderer>(BlockActorRendererId::Sign);
        if (renderer) mModel = tablePointer(renderer->mSignModel.get());
    }
    if (!mModel) return;
    mTable  = *mModel;
    *mModel = (hangingSign ? gHangingTable : gSignTable).functions();
    ++gHidden;
}

HiddenBoard::~HiddenBoard() {
    if (mModel) *mModel = mTable;
}

} // namespace bbbe::render
