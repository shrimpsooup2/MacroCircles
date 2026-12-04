#pragma once

// Measures the loaded macro's frame windows in the level itself (see core/WindowProbe.hpp).
//
// How it drives GD, borrowing from how bots do it:
//  - the macro is played the way bots play it: inputs go in from processQueuedButtons when
//    m_currentProgress / 2 reaches their frame;
//  - the game is stepped by hand, one 240 TPS physics step per GJBaseGameLayer::update call
//    (m_extraDelta cleared, dt = one step at the current time warp), as fast as it runs;
//  - saves are practice-mode checkpoints (createCheckpoint / storeCheckpoint, loaded by
//    resetLevel), plus a copy of the player fields GD's checkpoints leave out or round, the
//    same idea as the bots' "practice fix";
//  - a death is caught in PlayLayer::destroyPlayer and not acted on (like noclip), the level
//    end in levelComplete / the end animation.
// The screen is covered and the sound muted meanwhile; pausing cancels. Attempts and stats
// made while measuring are not counted.

#include "../core/FrameWindows.hpp"

#include <cstdint>
#include <string>

class PlayLayer;
class PlayerObject;
class GameObject;
class GJBaseGameLayer;

namespace mcmod {

class Measurer {
public:
    static Measurer& get();

    /// Measuring: the game is driven by us, not by real time or the player.
    bool active() const;
    /// Inside one of our update calls.
    bool stepping() const;
    /// One of our inputs is going into the game.
    bool injecting() const;

    /// Why measuring can't start now (empty if it can).
    std::string blocker() const;
    /// Ask, then measure. From the pause menu or Eclipse.
    void prompt();
    /// Start now (the level must be open). Returns false with `error` set if it can't.
    bool start(std::string& error);
    /// Stop without keeping anything.
    void cancel(std::string const& why);

    // ---- hooks
    void tick();
    void onQueuedButtons(GJBaseGameLayer* layer);
    /// true = swallow the death
    bool onDestroyPlayer(PlayLayer* layer, GameObject* object);
    /// true = swallow the level end
    bool onLevelEnd();
    /// true = swallow the pause
    bool onPause(bool unfocused);
    void onQuit(PlayLayer* layer);
    /// true = don't count this stat
    bool swallowStat() const;
};

} // namespace mcmod
