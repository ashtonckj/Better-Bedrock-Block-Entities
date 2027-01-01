#include "mod/BetterBlockEntities.h"

#include "mod/Command.h"
#include "render/Renderer.h"

#include "ll/api/Config.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/command/ClientCommandRegisterEvent.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/io/Logger.h"
#include "ll/api/mod/RegisterHelper.h"

#include <algorithm>
#include <exception>

namespace bbbe {

BetterBlockEntities& BetterBlockEntities::getInstance() {
    static BetterBlockEntities instance;
    return instance;
}

void BetterBlockEntities::applyConfig() {
    mConfig.rebuildsPerTick = std::clamp(mConfig.rebuildsPerTick, 1, 256);
    render::configure(mConfig);
}

bool BetterBlockEntities::load() {
    auto const path = getSelf().getConfigDir() / "config.json";
    try {
        if (!ll::config::loadConfig(mConfig, path)) ll::config::saveConfig(mConfig, path);
    } catch (std::exception const& error) {
        getSelf().getLogger().warn("Unreadable config.json, using defaults: {}", error.what());
        mConfig = Config{};
    }
    applyConfig();
    return true;
}

bool BetterBlockEntities::enable() {
    if (!render::install()) {
        getSelf().getLogger().error("Unable to install the render hooks; block entities stay vanilla");
        return false;
    }
    auto& bus = ll::event::EventBus::getInstance();
    mListeners.push_back(bus.emplaceListener<ll::event::ClientLevelTickEvent>([](auto&&) { render::tick(); }));
    mListeners.push_back(bus.emplaceListener<ll::event::ClientExitLevelEvent>([](auto&&) { render::reset(); }));
    mListeners.push_back(bus.emplaceListener<ll::event::ClientCommandRegisterEvent>([](auto&&) { registerCommand(); }));
    return true;
}

bool BetterBlockEntities::disable() {
    auto& bus = ll::event::EventBus::getInstance();
    for (auto const& listener : mListeners) bus.removeListener(listener);
    mListeners.clear();
    render::uninstall();
    return true;
}

void BetterBlockEntities::setEnabled(bool enabled) {
    mConfig.enabled = enabled;
    applyConfig();
    saveConfig();
}

void BetterBlockEntities::setOption(Option const& option, bool value) {
    mConfig.*option.value = value;
    applyConfig();
    saveConfig();
}

void BetterBlockEntities::saveConfig() {
    try {
        ll::config::saveConfig(mConfig, getSelf().getConfigDir() / "config.json");
    } catch (std::exception const& error) {
        getSelf().getLogger().warn("Unable to save config.json: {}", error.what());
    }
}

} // namespace bbbe

LL_REGISTER_MOD(bbbe::BetterBlockEntities, bbbe::BetterBlockEntities::getInstance());
