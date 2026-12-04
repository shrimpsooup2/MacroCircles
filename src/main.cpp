// Macro Circles: an osu!-style map, generated from a bot macro and the level's song,
// played on top of the real level. Entry point: settings, keybinds and input listeners.

#include "mod/Config.hpp"
#include "mod/Eclipse.hpp"
#include "mod/Game.hpp"
#include "mod/ui/TabletPopup.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/utils/Keyboard.hpp>

#include <string_view>

using namespace geode::prelude;
using namespace mcmod;

namespace {

bool changesMap(std::string_view key) {
    for (std::string_view k : {"layout-difficulty", "approach-rate", "circle-size", "hold-style", "hold-min",
                               "use-song", "song-notes"}) {
        if (k == key) return true;
    }
    return false;
}

void listenKey(char const* setting, int key) {
    listenForKeybindSettingPresses(setting, [key](Keybind const&, bool down, bool repeat, double timestamp) {
        auto& game = Game::get();
        if (repeat) return game.running();
        // true: the key was used for the circles and does not reach the game
        return down ? game.keyDown(key, timestamp) : game.keyUp(key, timestamp);
    });
}

} // namespace

$on_mod(Loaded) {
    reloadConfig();

    listenForAllSettingChanges([](std::string_view key, std::shared_ptr<SettingV3>) {
        reloadConfig();
        if (key == "use-song") Game::get().refreshSong();
        if (changesMap(key)) Game::get().queueRegenerate();
    });

    // osu! keys (rebindable in the mod settings)
    listenKey("key-1", KeyK1);
    listenKey("key-2", KeyK2);

    listenForKeybindSettingPresses("toggle-overlay", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat || !PlayLayer::get()) return false;
        Game::get().toggleOverlay();
        return true;
    });

    // M1 / M2. Returning Stop also keeps the click from becoming a GD touch (a jump).
    MouseInputEvent().listen([](MouseInputData& data) {
        if (!config().mouseButtons) return ListenerResult::Propagate;
        int key = -1;
        if (data.button == MouseInputData::Button::Left) key = KeyM1;
        else if (data.button == MouseInputData::Button::Right) key = KeyM2;
        if (key < 0) return ListenerResult::Propagate;
        auto& game = Game::get();
        bool used = data.action == MouseInputData::Action::Press ? game.keyDown(key, data.timestamp)
                                                                 : game.keyUp(key, data.timestamp);
        return used ? ListenerResult::Stop : ListenerResult::Propagate;
    }).leak();

#ifdef GEODE_IS_DESKTOP
    ButtonSettingPressedEventV3(Mod::get(), "tablet-area").listen([](std::string_view) {
        if (auto popup = TabletPopup::create()) popup->show();
        return ListenerResult::Propagate;
    }).leak();
#endif

    setupEclipse();
}
