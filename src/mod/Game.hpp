#pragma once

// The running map: loaded macro / windows / song, the generated beatmap, the judge, and
// the bridge between the player's osu! keys and the real game underneath.
//
// Clock: level time is the bot clock (m_currentProgress / 480 s, i.e. Eclipse frame / 240),
// so macro frames, the map and the judge all agree. A press is timed at the level time of
// the last game update plus the real time since then, so sub-frame timing survives.
//
// Your clicks drive the game: a press goes to the GD button / player of the note it is
// aimed at (Session::route), through GD's own input queue with the original timestamp,
// exactly like a native press. The game's own keys are filtered out while a map runs.

#include "../core/Beatmap.hpp"
#include "../core/FrameWindows.hpp"
#include "../core/InputMap.hpp"
#include "../core/Judge.hpp"
#include "../core/Macro.hpp"
#include "SongLoader.hpp"

#include <Geode/cocos/cocoa/CCGeometry.h>

#include <array>
#include <deque>
#include <optional>
#include <string>
#include <vector>

class PlayLayer;
class GJBaseGameLayer;
class GJGameLevel;

namespace mcmod {

class Overlay;

enum KeyId : int {
    KeyK1 = 0,
    KeyK2 = 1,
    KeyM1 = 2,
    KeyM2 = 3,
    KeyTouch1 = 4,
    KeyTouch2 = 5,
    KeyCount = 6,
};

struct TrailPoint {
    mc::Vec2 pos;
    double time = 0.0;
};

class Game {
public:
    static Game& get();

    // ---- data
    bool loadMacro(std::string const& path, std::string& error);
    bool loadWindows(std::string const& path, std::string& error);
    void clearMacro();
    void clearWindows();
    /// Rebuild the map from the loaded data and the current settings.
    /// Mid-attempt the new map starts at the next attempt.
    void regenerate();
    /// Coalesce several setting changes into one regeneration on the next frame.
    void queueRegenerate();
    /// Start reading the level's song if it is wanted and not read yet.
    void refreshSong();

    /// Measured windows (Measurer): use them now and keep them for this macro.
    void setMeasuredWindows(mc::FrameWindowSet set, size_t measured, size_t total);

    bool hasMacro() const { return m_macro.has_value(); }
    mc::Macro const* macroData() const { return m_macro ? &*m_macro : nullptr; }
    bool twoPlayer() const { return m_twoPlayer; }
    bool windowsMeasured() const { return m_windowsMeasured; }
    bool hasMap() const { return !m_map.objects.empty(); }
    std::string const& macroName() const { return m_macroName; }
    std::string const& windowsName() const { return m_windowsName; }
    bool songReady() const { return m_song != nullptr; }
    bool songLoading() const { return m_songLoading; }
    mc::Beatmap const& map() const { return m_map; }
    mc::Session const& session() const { return m_session; }

    // ---- level lifecycle (called from hooks)
    void attach(PlayLayer* layer);
    void detach(PlayLayer* layer);
    void onReset();
    void onFrame();
    void onPause();
    void onResume();
    void onComplete();
    /// "Macro plays" mode: feed the macro to the game. Called after GD processed its input queue.
    void playMacro(GJBaseGameLayer* layer);

    // ---- input
    /// A map is loaded and running in an unpaused level.
    bool running() const;
    /// osu! key down / up. Returns true when the key was used (stop it from reaching the game).
    bool keyDown(int key, double timestamp);
    bool keyUp(int key, double timestamp);
    /// Touch / click position in cocos points (mobile cursor).
    void setPointer(cocos2d::CCPoint point);
    /// Filter for GJBaseGameLayer::handleButton. false = swallow the game's own input.
    bool allowGameButton(bool down, int button);
    void toggleOverlay();
    bool overlayEnabled() const { return m_overlayEnabled; }

    // ---- view
    double levelTime() const { return m_clockLevel; }
    mc::Vec2 cursor() const { return m_cursor; }
    std::deque<TrailPoint> const& trail() const { return m_trail; }
    bool keyHeld(int key) const { return m_keys[key].down; }
    int keyCount(int key) const { return m_keys[key].presses; }
    bool completed() const { return m_completed; }
    std::vector<mc::JudgeEvent> takeEvents();
    static mc::ScreenLayout layout();
    /// Playfield point -> cocos position (points, y up) and back.
    static cocos2d::CCPoint toCocos(mc::Vec2 p);
    static mc::Vec2 fromCocos(cocos2d::CCPoint p);
    /// Pointer position normalised over the monitor it is on (what a tablet driver maps the pen to).
    static bool absolutePointer(double& nx, double& ny);

private:
    struct KeyState {
        bool down = false;
        int presses = 0;
        bool forwarded = false;
        int button = 1;
        bool player2 = false;
    };

    // data
    std::optional<mc::Macro> m_macro;
    std::string m_macroName;
    std::optional<mc::FrameWindowSet> m_windows;
    std::string m_windowsName;
    bool m_windowsMeasured = false;
    SongPtr m_song;
    bool m_songLoading = false;
    std::string m_levelKey;
    float m_songOffset = 0.f;
    bool m_twoPlayer = false;

    mc::Beatmap m_map;
    std::optional<mc::Beatmap> m_pendingMap;
    mc::Session m_session;

    // level
    PlayLayer* m_layer = nullptr;
    Overlay* m_overlay = nullptr;
    bool m_overlayEnabled = true;
    bool m_completed = false;
    double m_clockLevel = 0.0;
    double m_clockStamp = 0.0;

    // input
    std::array<KeyState, KeyCount> m_keys{};
    int m_gameHeld[4][2] = {};      // presses we sent per GD button / player and not released yet
    int m_allowPress[4] = {};       // presses we queued that GD has not handled yet
    bool m_injecting = false;
    bool m_regenQueued = false;
    mc::Vec2 m_cursor{256.f, 192.f};
    cocos2d::CCPoint m_lastMouse{-1.f, -1.f};
    cocos2d::CCPoint m_pointer{-1.f, -1.f};
    std::deque<TrailPoint> m_trail;
    std::vector<mc::JudgeEvent> m_events;

    // macro playback
    size_t m_playIndex = 0;

    void applyMap(mc::Beatmap map);
    void startSong(GJGameLevel* level);
    void loadRemembered(GJGameLevel* level);
    /// Where measured windows for the loaded macro are kept (empty without a macro).
    std::string measuredPath(bool legacy = false) const;
    /// Use measured windows saved earlier for the loaded macro, if there are any.
    bool loadMeasured();
    void dropMeasured();
    void releaseAll(double timestamp);
    void sendToGame(int button, bool down, bool player2, double timestamp);
    void sampleCursor();
    double judgeTime(double timestamp) const;
    double currentLevelTime() const;
    bool live() const;
    void seekPlayback(double time);
};

} // namespace mcmod
