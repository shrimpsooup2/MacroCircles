#include "Config.hpp"

#include <Geode/loader/Mod.hpp>
#include <Geode/loader/SettingV3.hpp>

#include <algorithm>

using namespace geode::prelude;

namespace mcmod {

namespace {

Config g_config;

template <class T>
T setting(char const* key) {
    return Mod::get()->getSettingValue<T>(key);
}

double saved(char const* key, double fallback) {
    return Mod::get()->getSavedValue<double>(key, fallback);
}

} // namespace

Config const& config() {
    return g_config;
}

mc::JudgeSettings Config::judge() const {
    mc::JudgeSettings j;
    j.requireAim = true;
    j.noFail = noFail;
    j.realign = realignNotes;
    return j;
}

void reloadConfig() {
    Config c;
    c.macroPlays = setting<bool>("macro-plays");
    c.aimGate = setting<bool>("aim-gate");
    c.blockGameKeys = setting<bool>("block-game-keys");
    c.noFail = setting<bool>("no-fail");

    c.mouseButtons = setting<bool>("mouse-buttons");
#if defined(GEODE_IS_DESKTOP)
    c.input.tabletMode = setting<bool>("tablet-mode");
    c.input.mouseSensitivity = setting<double>("mouse-sensitivity");
#endif
    mc::TabletArea a;
    a.tabletWidth = saved("tablet-full-w", a.tabletWidth);
    a.tabletHeight = saved("tablet-full-h", a.tabletHeight);
    a.width = saved("tablet-area-w", a.width);
    a.height = saved("tablet-area-h", a.height);
    a.centerX = saved("tablet-area-x", a.centerX);
    a.centerY = saved("tablet-area-y", a.centerY);
    a.rotation = saved("tablet-area-rot", a.rotation);
    a.lockAspect = Mod::get()->getSavedValue<bool>("tablet-lock-aspect", true);
    a.clampToArea = Mod::get()->getSavedValue<bool>("tablet-clamp", true);
    c.input.area = a;
    c.input.target = Mod::get()->getSavedValue<bool>("tablet-target-playfield", false)
        ? mc::MapTarget::Playfield : mc::MapTarget::Screen;

    auto& g = c.gen;
    g.layoutDifficulty = std::clamp(setting<double>("layout-difficulty"), 0.0, 10.0);
    g.approachRate = setting<double>("approach-rate");
    g.circleSize = setting<double>("circle-size");
    auto holds = setting<std::string>("hold-style");
    g.holdStyle = holds == "Hold circle" ? mc::HoldStyle::HoldCircle
                : holds == "Slider" ? mc::HoldStyle::Slider
                : holds == "Tap" ? mc::HoldStyle::Tap
                : mc::HoldStyle::Auto;
    g.holdMinDuration = setting<double>("hold-min");
    g.useSong = setting<bool>("use-song");
    g.songNotes = setting<bool>("song-notes");
    c.offsetSeconds = static_cast<double>(setting<int64_t>("audio-offset")) / 1000.0;
    c.realignNotes = setting<bool>("realign-notes");
    c.measureRealign = setting<bool>("measure-realign");
    c.measureThinSpam = setting<bool>("measure-thin-spam");
    c.measureSkipDeco = setting<bool>("measure-skip-deco");

    c.dim = static_cast<float>(setting<double>("dim"));
    c.showHud = setting<bool>("show-hud");
    c.showKeys = setting<bool>("show-keys");
    c.showErrorMeter = setting<bool>("show-error-meter");
    c.showTimingBar = setting<bool>("show-timing-bar");
    c.cursorTrail = setting<bool>("cursor-trail");

    g_config = c;
}

void saveTabletArea(mc::TabletArea const& a, mc::MapTarget target) {
    auto* mod = Mod::get();
    mod->setSavedValue<double>("tablet-full-w", a.tabletWidth);
    mod->setSavedValue<double>("tablet-full-h", a.tabletHeight);
    mod->setSavedValue<double>("tablet-area-w", a.width);
    mod->setSavedValue<double>("tablet-area-h", a.height);
    mod->setSavedValue<double>("tablet-area-x", a.centerX);
    mod->setSavedValue<double>("tablet-area-y", a.centerY);
    mod->setSavedValue<double>("tablet-area-rot", a.rotation);
    mod->setSavedValue<bool>("tablet-lock-aspect", a.lockAspect);
    mod->setSavedValue<bool>("tablet-clamp", a.clampToArea);
    mod->setSavedValue<bool>("tablet-target-playfield", target == mc::MapTarget::Playfield);
    g_config.input.area = a;
    g_config.input.target = target;
}

void setLayoutDifficulty(double value) {
    Mod::get()->setSettingValue<double>("layout-difficulty", std::clamp(value, 0.0, 10.0));
    // the settings listener reloads the config
}

} // namespace mcmod
