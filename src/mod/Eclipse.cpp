#include "Eclipse.hpp"

#include "Config.hpp"
#include "Game.hpp"
#include "Measure.hpp"
#include "ui/MapPopup.hpp"
#include "ui/TabletPopup.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>

// The Eclipse API is header-only and talks to Eclipse through events, so it is safe to
// include even when Eclipse is not installed. The headers come with the dependency, in
// geode-deps/eclipse.eclipse-menu/: at its root when that Eclipse was built for Geode v6 (the
// CLI drops include/ from v6 mods' headers), under include/ for the Geode v5 ones (GD 2.2081).
// CI builds must find them (MC_REQUIRE_ECLIPSE), or the tab would be left out without a word.
#if __has_include(<eclipse.eclipse-menu/eclipse.hpp>)
#include <eclipse.eclipse-menu/eclipse.hpp>
#define MC_HAS_ECLIPSE 1
#elif __has_include(<eclipse.eclipse-menu/include/eclipse.hpp>)
#include <eclipse.eclipse-menu/include/eclipse.hpp>
#define MC_HAS_ECLIPSE 1
#elif defined(MC_REQUIRE_ECLIPSE)
#error "Eclipse's API headers are not in geode-deps, so the Eclipse tab would be left out"
#endif

using namespace geode::prelude;

namespace mcmod {

void setupEclipse() {
#ifdef MC_HAS_ECLIPSE
    if (!Loader::get()->isModLoaded("eclipse.eclipse-menu")) {
        log::info("Eclipse is not loaded: no Eclipse tab");
        return;
    }
    if (!eclipse::__internal__::getVTable().Config_getBool) {
        log::warn("Eclipse is loaded but its API did not answer: no Eclipse tab");
        return;
    }

    auto tab = eclipse::MenuTab::find("Macro Circles");
    tab.addButton("Map", [] {
        if (auto popup = MapPopup::create()) popup->show();
    }).setDescription("Load a macro and frame windows, set the layout difficulty.");
    tab.addButton("Measure frame windows", [] {
        Measurer::get().prompt();
    }).setDescription("Replay the macro in the level and find how many frames each click has.");

    for (char const* key : {"macro-plays", "aim-gate", "no-fail"}) {
        if (auto setting = Mod::get()->getSetting(key)) tab.addModSettingToggle(setting);
    }

    auto layout = tab.addInputFloat("macro-circles.layout", "Layout difficulty", [](float value) {
        setLayoutDifficulty(value);
    });
    layout.setMinValue(0.f).setMaxValue(10.f).setFormat("%.1f");
    layout.setDescription("0: close and smooth. 10: wide jumps and sharp angles.");
    eclipse::config::set<float>("macro-circles.layout", static_cast<float>(config().gen.layoutDifficulty));
    listenForSettingChanges<double>("layout-difficulty", [](double value) {
        eclipse::config::set<float>("macro-circles.layout", static_cast<float>(value));
    });

#ifdef GEODE_IS_DESKTOP
    tab.addButton("Tablet area", [] {
        if (auto popup = TabletPopup::create()) popup->show();
    });
#endif
    tab.addButton("Keys and settings", [] {
        openSettingsPopup(Mod::get(), false);
    });
    log::info("Added the Macro Circles tab to Eclipse");
#else
    log::info("Built without Eclipse's API: no Eclipse tab");
#endif
}

bool eclipseBotBusy() {
#ifdef MC_HAS_ECLIPSE
    if (!Loader::get()->isModLoaded("eclipse.eclipse-menu")) return false;
    // 0 disabled, 1 recording, 2 playing back
    return eclipse::config::getInternal<int>("bot.state", 0) != 0;
#else
    return false;
#endif
}

} // namespace mcmod
