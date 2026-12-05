#include "Game.hpp"

#include "Compat.hpp"
#include "Config.hpp"
#include "Measure.hpp"
#include "Overlay.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GJBaseGameLayer.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/UILayer.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/cocos.hpp>

#ifdef GEODE_IS_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>

using namespace geode::prelude;

namespace mcmod {

namespace {

constexpr double kProgressPerSecond = 480.0;  // m_currentProgress ticks twice per 240 TPS step since 2.208

std::filesystem::path fsPath(std::string const& utf8Path) {
    std::u8string u8(utf8Path.begin(), utf8Path.end());
    return std::filesystem::path(u8);
}

std::vector<uint8_t> readFile(std::string const& utf8Path, std::string& error) {
    std::ifstream in(fsPath(utf8Path), std::ios::binary);
    if (!in) {
        error = "can't open the file";
        return {};
    }
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string fileName(std::string const& utf8Path) {
    auto slash = utf8Path.find_last_of("/\\");
    return slash == std::string::npos ? utf8Path : utf8Path.substr(slash + 1);
}

std::string levelKey(GJGameLevel* level) {
    if (!level) return "none";
    int id = level->m_levelID.value();
    if (id > 0) return fmt::format("id-{}", id);
    return fmt::format("local-{}", std::hash<std::string>{}(std::string(level->m_levelName)));
}

bool pointerOnMonitor(double& nx, double& ny) {
#ifdef GEODE_IS_WINDOWS
    // Tablet drivers move the OS cursor in absolute mode; read it against the monitor it is on.
    POINT p;
    if (!GetCursorPos(&p)) return false;
    HMONITOR monitor = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return false;
    auto const& r = info.rcMonitor;
    if (r.right <= r.left || r.bottom <= r.top) return false;
    nx = static_cast<double>(p.x - r.left) / static_cast<double>(r.right - r.left);
    ny = static_cast<double>(p.y - r.top) / static_cast<double>(r.bottom - r.top);
    return true;
#else
    // elsewhere: the game window (fullscreen covers the monitor)
    auto mouse = geode::cocos::getMousePos();
    auto win = CCDirector::sharedDirector()->getWinSize();
    if (win.width <= 0 || win.height <= 0) return false;
    nx = mouse.x / win.width;
    ny = 1.0 - mouse.y / win.height;
    return true;
#endif
}

} // namespace

bool Game::absolutePointer(double& nx, double& ny) {
    return pointerOnMonitor(nx, ny);
}

Game& Game::get() {
    static Game instance;
    return instance;
}

// ------------------------------------------------------------------ geometry

mc::ScreenLayout Game::layout() {
    auto win = CCDirector::sharedDirector()->getWinSize();
    return mc::ScreenLayout::forScreen(win.width, win.height);
}

CCPoint Game::toCocos(mc::Vec2 p) {
    auto l = layout();
    auto s = l.toScreen(p);
    return {s.x, static_cast<float>(l.screenH - s.y)};
}

mc::Vec2 Game::fromCocos(CCPoint p) {
    auto l = layout();
    return l.toPlayfield(p.x, l.screenH - p.y);
}

// ------------------------------------------------------------------ data

bool Game::loadMacro(std::string const& path, std::string& error) {
    auto data = readFile(path, error);
    if (data.empty()) {
        if (error.empty()) error = "the file is empty";
        return false;
    }
    auto parsed = mc::parseMacro(data, path);
    if (!parsed.ok) {
        error = parsed.error;
        return false;
    }
    if (parsed.macro.pressCount() == 0) {
        error = "the macro has no clicks";
        return false;
    }
    m_macro = std::move(parsed.macro);
    m_macroName = fileName(path);
    if (!m_levelKey.empty()) Mod::get()->setSavedValue<std::string>("macro:" + m_levelKey, path);
    // measured windows belong to the macro they were measured with
    if (m_windowsMeasured) dropMeasured();
    if (!m_windows) loadMeasured();
    regenerate();
    return true;
}

bool Game::loadWindows(std::string const& path, std::string& error) {
    auto data = readFile(path, error);
    if (data.empty()) {
        if (error.empty()) error = "the file is empty";
        return false;
    }
    auto parsed = mc::parseFrameWindows(data, path);
    if (!parsed.ok) {
        error = parsed.error;
        return false;
    }
    m_windows = std::move(parsed.set);
    m_windowsName = fileName(path);
    m_windowsMeasured = false;
    if (!m_levelKey.empty()) Mod::get()->setSavedValue<std::string>("fwc:" + m_levelKey, path);
    regenerate();
    return true;
}

std::string Game::measuredPath(bool legacy) const {
    if (!m_macro || m_levelKey.empty()) return "";
    auto dir = Mod::get()->getSaveDir() / "windows";
    // .mcw keeps the measured sides and realign tables; .fwc is what 0.2 saved (windows only)
    return pathUtf8(dir / fmt::format("{}-{:016x}.{}", m_levelKey, mc::macroHash(*m_macro), legacy ? "fwc" : "mcw"));
}

bool Game::loadMeasured() {
    auto path = measuredPath(false);
    if (path.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::exists(fsPath(path), ec)) path = measuredPath(true);
    if (!std::filesystem::exists(fsPath(path), ec)) return false;
    std::string error;
    auto data = readFile(path, error);
    auto parsed = data.empty() ? mc::FrameWindowParseResult{} : mc::parseFrameWindows(data, path);
    if (!parsed.ok) return false;
    m_windows = std::move(parsed.set);
    m_windowsName = fmt::format("measured ({} clicks)", m_windows->knownCount());
    m_windowsMeasured = true;
    return true;
}

void Game::dropMeasured() {
    m_windows.reset();
    m_windowsName.clear();
    m_windowsMeasured = false;
    if (!m_levelKey.empty()) Mod::get()->setSavedValue<std::string>("fwc:" + m_levelKey, "");
}

void Game::setMeasuredWindows(mc::FrameWindowSet set, size_t measured, size_t total) {
    set.format = "measured";
    auto path = measuredPath();
    if (!path.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(fsPath(path).parent_path(), ec);
        auto bytes = mc::writeMcw1(set);
        std::ofstream out(fsPath(path), std::ios::binary | std::ios::trunc);
        if (out) out.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out) log::warn("couldn't save measured windows to {}", path);
    }
    m_windows = std::move(set);
    m_windowsName = measured == total ? fmt::format("measured ({} clicks)", measured)
                                      : fmt::format("measured ({} of {})", measured, total);
    m_windowsMeasured = true;
    // the measured file is found again from the macro; a loaded file would only get in the way
    if (!m_levelKey.empty()) Mod::get()->setSavedValue<std::string>("fwc:" + m_levelKey, "");
    regenerate();
}

void Game::clearMacro() {
    m_macro.reset();
    m_macroName.clear();
    if (!m_levelKey.empty()) Mod::get()->setSavedValue<std::string>("macro:" + m_levelKey, "");
    regenerate();
}

void Game::clearWindows() {
    m_windows.reset();
    m_windowsName.clear();
    m_windowsMeasured = false;
    if (!m_levelKey.empty()) Mod::get()->setSavedValue<std::string>("fwc:" + m_levelKey, "");
    regenerate();
}

void Game::loadRemembered(GJGameLevel*) {
    std::string error;
    auto macroPath = Mod::get()->getSavedValue<std::string>("macro:" + m_levelKey, "");
    if (!macroPath.empty()) {
        auto data = readFile(macroPath, error);
        auto parsed = data.empty() ? mc::MacroParseResult{} : mc::parseMacro(data, macroPath);
        if (parsed.ok) {
            m_macro = std::move(parsed.macro);
            m_macroName = fileName(macroPath);
        } else {
            log::warn("remembered macro {} did not load: {}", macroPath, parsed.error.empty() ? error : parsed.error);
        }
    }
    auto fwcPath = Mod::get()->getSavedValue<std::string>("fwc:" + m_levelKey, "");
    if (!fwcPath.empty()) {
        auto data = readFile(fwcPath, error);
        auto parsed = data.empty() ? mc::FrameWindowParseResult{} : mc::parseFrameWindows(data, fwcPath);
        if (parsed.ok) {
            m_windows = std::move(parsed.set);
            m_windowsName = fileName(fwcPath);
            m_windowsMeasured = false;
        }
    }
    if (!m_windows) loadMeasured();
}

void Game::startSong(GJGameLevel* level) {
    if (m_song || m_songLoading || !config().gen.useSong) return;
    auto path = songPathForLevel(level);
    if (path.empty()) return;
    m_songLoading = true;
    analyzeSongAsync(path, [key = m_levelKey](SongPtr song) {
        auto& game = Game::get();
        if (game.m_levelKey != key) return;
        game.m_songLoading = false;
        game.m_song = std::move(song);
        if (game.m_song) game.regenerate();
    });
}

void Game::regenerate() {
    if (!m_macro) {
        m_pendingMap.reset();
        applyMap({});
        return;
    }
    auto const& c = config();
    mc::Macro macro = *m_macro;
    if (!m_twoPlayer) mc::mergePlayers(macro);

    mc::GeneratorSettings gen = c.gen;
    gen.songOffset = m_songOffset;
    gen.seed = std::hash<std::string>{}(m_levelKey);
    mc::SongAnalysis const* song = gen.useSong ? m_song.get() : nullptr;
    auto map = mc::generateBeatmap(macro, m_windows ? &*m_windows : nullptr, song, gen);
    log::info("{}", map.summary());

    // swapping the map under the player mid-attempt would be unfair: wait for the next one
    if (m_layer && !m_completed && hasMap() && currentLevelTime() > 0.25) {
        m_pendingMap = std::move(map);
        Notification::create("Map updated - starts next attempt", NotificationIcon::Info, 1.5f)->show();
    } else {
        m_pendingMap.reset();
        applyMap(std::move(map));
    }
}

void Game::queueRegenerate() {
    if (m_regenQueued) return;
    m_regenQueued = true;
    geode::queueInMainThread([] {
        auto& game = Game::get();
        game.m_regenQueued = false;
        game.regenerate();
    });
}

void Game::refreshSong() {
    if (m_layer && m_macro) startSong(m_layer->m_level);
}

void Game::applyMap(mc::Beatmap map) {
    m_map = std::move(map);
    m_session.load(&m_map, config().judge());
    m_session.restart(m_layer ? currentLevelTime() - config().offsetSeconds : 0.0);
    m_events.clear();
    if (m_overlay) m_overlay->onMapChanged();
}

// ------------------------------------------------------------------ lifecycle

bool Game::live() const {
    // the level we attached to is still the one being played (guards against a stale pointer)
    return m_layer && PlayLayer::get() == m_layer;
}

double Game::currentLevelTime() const {
    if (!live()) return m_clockLevel;
    return static_cast<double>(m_layer->m_gameState.m_currentProgress) / kProgressPerSecond;
}

void Game::attach(PlayLayer* layer) {
    m_layer = layer;
    m_completed = false;
    m_twoPlayer = layer->m_levelSettings && layer->m_levelSettings->m_twoPlayerMode;
    m_songOffset = layer->m_levelSettings ? layer->m_levelSettings->m_songOffset : 0.f;

    auto key = levelKey(layer->m_level);
    if (key != m_levelKey) {
        m_levelKey = key;
        m_macro.reset();
        m_macroName.clear();
        m_windows.reset();
        m_windowsName.clear();
        m_windowsMeasured = false;
        m_song.reset();
        m_songLoading = false;
        m_pendingMap.reset();
        loadRemembered(layer->m_level);
    }

    m_keys = {};
    std::memset(m_gameHeld, 0, sizeof(m_gameHeld));
    std::memset(m_allowPress, 0, sizeof(m_allowPress));
    m_trail.clear();
    m_events.clear();
    m_lastMouse = CCPoint(-1.f, -1.f);
    m_clockLevel = 0.0;
    m_clockStamp = geode::utils::getInputTimestamp();

    m_overlay = Overlay::create();
    if (layer->m_uiLayer) layer->m_uiLayer->addChild(m_overlay, -1);
    else layer->addChild(m_overlay, 100);
    m_overlay->setVisible(m_overlayEnabled);

    if (m_macro) {
        regenerate();
        startSong(layer->m_level);
    } else {
        applyMap({});
    }
}

void Game::detach(PlayLayer* layer) {
    if (layer != m_layer) return;
    // GD drops its own button state with the level; only our bookkeeping needs clearing
    releaseAll(geode::utils::getInputTimestamp());
    m_layer = nullptr;
    m_overlay = nullptr;  // owned by the layer's node tree
}

void Game::onReset() {
    if (!live()) return;
    double now = geode::utils::getInputTimestamp();
    // let go of anything we still hold in the game; keys held across the reset need a new press
    for (auto& k : m_keys) {
        if (k.down && k.forwarded) sendToGame(k.button, false, k.player2, now);
        k.down = false;
        k.forwarded = false;
    }
    std::memset(m_gameHeld, 0, sizeof(m_gameHeld));
    std::memset(m_allowPress, 0, sizeof(m_allowPress));

    if (m_pendingMap) {
        m_map = std::move(*m_pendingMap);
        m_pendingMap.reset();
        m_session.load(&m_map, config().judge());
        if (m_overlay) m_overlay->onMapChanged();
    }
    m_completed = false;
    m_clockLevel = currentLevelTime();
    m_clockStamp = now;
    m_session.setSettings(config().judge());
    m_session.restart(m_clockLevel - config().offsetSeconds);
    m_events.clear();
    m_trail.clear();
    seekPlayback(m_clockLevel);
    if (m_overlay) m_overlay->onReset();
}

void Game::onFrame() {
    if (!m_layer || PlayLayer::get() != m_layer) return;
    m_clockLevel = currentLevelTime();
    m_clockStamp = geode::utils::getInputTimestamp();
    sampleCursor();

    if (config().cursorTrail) {
        m_trail.push_back({m_cursor, m_clockStamp});
        while (!m_trail.empty() && m_clockStamp - m_trail.front().time > 0.12) m_trail.pop_front();
    } else {
        m_trail.clear();
    }

    if (hasMap() && !m_completed) {
        m_session.update(m_clockLevel - config().offsetSeconds, m_cursor);
        auto events = m_session.takeEvents();
        m_events.insert(m_events.end(), events.begin(), events.end());
        if (m_events.size() > 256) m_events.erase(m_events.begin(), m_events.end() - 256);
    }
    if (m_overlay) m_overlay->refresh();
}

void Game::onPause() {
    releaseAll(geode::utils::getInputTimestamp());
}

void Game::onResume() {
    m_lastMouse = CCPoint(-1.f, -1.f);
    m_clockStamp = geode::utils::getInputTimestamp();
}

void Game::onComplete() {
    releaseAll(geode::utils::getInputTimestamp());
    m_completed = true;
    if (m_overlay) m_overlay->showResults();
}

void Game::seekPlayback(double time) {
    m_playIndex = 0;
    if (!m_macro) return;
    auto const& in = m_macro->inputs;
    double fps = m_macro->fps;
    m_playIndex = static_cast<size_t>(std::partition_point(in.begin(), in.end(), [&](mc::MacroInput const& i) {
        return static_cast<double>(i.frame) / fps < time - 1e-9;
    }) - in.begin());
}

void Game::playMacro(GJBaseGameLayer* layer) {
    if (!m_macro || layer != m_layer || !config().macroPlays || !m_overlayEnabled) return;
    auto const& in = m_macro->inputs;
    double const t = currentLevelTime();
    double const fps = m_macro->fps;
    while (m_playIndex < in.size() && static_cast<double>(in[m_playIndex].frame) / fps <= t + 1e-9) {
        auto const& i = in[m_playIndex++];
        m_injecting = true;
        layer->handleButton(i.down, i.button, !(m_twoPlayer && i.player2));
        m_injecting = false;
    }
}

// ------------------------------------------------------------------ input

bool Game::running() const {
    return live() && !m_layer->m_isPaused && !m_completed
        && m_overlayEnabled && hasMap() && !Measurer::get().active();
}

double Game::judgeTime(double timestamp) const {
    double dt = timestamp > 0.0 ? timestamp - m_clockStamp : 0.0;
    float scale = CCDirector::sharedDirector()->getScheduler()->getTimeScale();
    dt = std::clamp(dt, -0.05, 0.25) * static_cast<double>(scale);
    return m_clockLevel + dt - config().offsetSeconds;
}

void Game::sampleCursor() {
#if defined(GEODE_IS_MOBILE)
    if (m_pointer.x >= 0.f) m_cursor = fromCocos(m_pointer);
#else
    auto const& c = config();
    if (c.input.tabletMode) {
        double nx = 0, ny = 0;
        if (absolutePointer(nx, ny)) m_cursor = mc::mapAbsolute(nx, ny, c.input, layout());
        return;
    }
    auto mouse = geode::cocos::getMousePos();
    if (std::abs(c.input.mouseSensitivity - 1.0) < 1e-3 || m_lastMouse.x < 0.f) {
        m_cursor = fromCocos(mouse);
    } else {
        // relative: scale the pointer's movement (y flipped to the playfield's y-down)
        m_cursor = mc::mapRelative(m_cursor, mouse.x - m_lastMouse.x, -(mouse.y - m_lastMouse.y), c.input, layout());
    }
    m_lastMouse = mouse;
#endif
}

void Game::setPointer(CCPoint point) {
    m_pointer = point;
}

void Game::sendToGame(int button, bool down, bool player2, double timestamp) {
    if (!live() || button < 1 || button > 3) return;
    if (!m_twoPlayer) player2 = false;
    if (down) ++m_allowPress[button];
    // GD's own input queue: the press lands on the same physics step a native press would
#ifdef GEODE_IS_WINDOWS
    PlayerButtonCommand command = {};
    command.m_button = static_cast<PlayerButton>(button);
    command.m_isPush = down;
    command.m_isPlayer2 = player2;
    command.m_timestamp = timestamp;
    m_layer->m_queuedButtons.push_back(command);
#else
    m_layer->queueButton(button, down, player2, timestamp);
#endif
}

bool Game::keyDown(int key, double timestamp) {
    if (key < 0 || key >= KeyCount || !running()) return false;
    auto& k = m_keys[key];
    if (k.down) return true;  // auto-repeat
    sampleCursor();
    k.down = true;
    ++k.presses;
    k.forwarded = false;

    auto const& c = config();
    if (!c.macroPlays) {
        auto route = m_session.route(m_cursor, c.aimGate);
        if (route.forward) {
            int const b = route.button;
            bool const p2 = m_twoPlayer && route.player2;
            int& held = m_gameHeld[b][p2 ? 1 : 0];
            if (held > 0) sendToGame(b, false, p2, timestamp);  // the other key still holds it: re-press
            sendToGame(b, true, p2, timestamp);
            ++held;
            k.forwarded = true;
            k.button = b;
            k.player2 = p2;
        }
    }
    m_session.press(key, judgeTime(timestamp), m_cursor);
    return true;
}

bool Game::keyUp(int key, double timestamp) {
    if (key < 0 || key >= KeyCount) return false;
    auto& k = m_keys[key];
    if (!k.down) return running();
    k.down = false;
    if (k.forwarded) {
        int& held = m_gameHeld[k.button][k.player2 ? 1 : 0];
        if (held > 0 && --held == 0) sendToGame(k.button, false, k.player2, timestamp);
        k.forwarded = false;
    }
    if (hasMap()) m_session.release(key, judgeTime(timestamp));
    return true;
}

void Game::releaseAll(double timestamp) {
    for (int key = 0; key < KeyCount; ++key) {
        if (m_keys[key].down) keyUp(key, timestamp);
    }
}

bool Game::allowGameButton(bool down, int button) {
    if (m_injecting || !running() || !down) return true;  // releases always pass
    if (button >= 1 && button <= 3 && m_allowPress[button] > 0) {
        --m_allowPress[button];
        return true;
    }
    auto const& c = config();
    if (c.macroPlays) return false;   // the macro plays: keep stray presses out
    return !c.blockGameKeys;
}

void Game::toggleOverlay() {
    if (m_overlayEnabled) releaseAll(geode::utils::getInputTimestamp());
    m_overlayEnabled = !m_overlayEnabled;
    if (m_overlay) m_overlay->setVisible(m_overlayEnabled);
}

std::vector<mc::JudgeEvent> Game::takeEvents() {
    return std::exchange(m_events, {});
}

} // namespace mcmod
