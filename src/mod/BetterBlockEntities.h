#pragma once

#include "mod/Config.h"

#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"

#include <vector>

namespace bbbe {

class BetterBlockEntities {
public:
    static BetterBlockEntities& getInstance();

    BetterBlockEntities() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }
    [[nodiscard]] Config const&       getConfig() const { return mConfig; }

    bool load();
    bool enable();
    bool disable();

    void setEnabled(bool enabled);
    void setOption(Option const& option, bool value);

private:
    void applyConfig();
    void saveConfig();

    ll::mod::NativeMod&                 mSelf;
    Config                              mConfig;
    std::vector<ll::event::ListenerPtr> mListeners;
};

} // namespace bbbe
