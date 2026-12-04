#pragma once

// Gameplay rules for the overlay: hit windows, notelock, sliders, combo, score, HP.
// Times are level seconds (same clock as HitObject::time); positions are playfield units.

#include "Beatmap.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace mc {

enum class Judgement : uint8_t { None, Great, Ok, Meh, Miss };

int judgementValue(Judgement j);  // 300 / 100 / 50 / 0

struct JudgeSettings {
    bool requireAim = true;          // the press must land on the circle (mouse / touch)
    bool realign = true;             // a click that lands off moves the next notes the way the level needs
    float aimLeniency = 1.0f;        // multiplier on the circle radius for the aim check
    double earlyMissWindow = 0.08;   // presses this far before the 50-window still count as a miss
    bool sliderFollow = false;       // cursor must stay on the slider ball
    bool noFail = true;
    double hpDrain = 1.0;
};

enum class ObjectState : uint8_t { Pending, Holding, Done, Skipped };

struct ObjectRuntime {
    ObjectState state = ObjectState::Pending;
    Judgement head = Judgement::None;
    Judgement result = Judgement::None;
    double hitOffset = 0.0;   // press time - object time
    double doneTime = 0.0;
    int key = -1;
    bool sliderBroken = false;
    // moved by an earlier click that landed off (measured realign tables), seconds
    double shift = 0.0;
    double endShift = 0.0;
};

struct JudgeEvent {
    size_t object = 0;
    Judgement judgement = Judgement::None;
    double time = 0.0;
    double offset = 0.0;
    Vec2 pos;
    bool sliderHead = false;  // informational: slider head was hit (final result comes later)
};

struct JudgeStats {
    uint64_t score = 0;
    int combo = 0;
    int maxCombo = 0;
    int n300 = 0, n100 = 0, n50 = 0, nMiss = 0;
    int sliderBreaks = 0;
    double hp = 1.0;
    double offsetSum = 0.0, offsetSqSum = 0.0;
    int offsetCount = 0;

    int judged() const { return n300 + n100 + n50 + nMiss; }
    double accuracy() const;          // 0..1
    std::string rank() const;         // SS S A B C D
    double meanOffsetMs() const;      // negative = early
    double unstableRate() const;      // 10x stddev in ms (osu! convention)
};

/// Where one of the player's presses goes in the game. The overlay sits on the real game:
/// presses become GD inputs, for the player / button of the note they are aimed at.
struct InputRoute {
    bool forward = false;     // send it to the game
    uint8_t button = 1;       // GD PlayerButton (1 jump, 2 left, 3 right)
    bool player2 = false;
    bool onTarget = false;    // the press is on the next note
    long long object = -1;    // that note (-1: none left)
};

class Session {
public:
    void load(Beatmap const* map, JudgeSettings settings);
    void setSettings(JudgeSettings settings) { m_settings = settings; }
    JudgeSettings const& settings() const { return m_settings; }

    /// Start a new attempt at `fromTime`; anything that can no longer be hit is skipped.
    void restart(double fromTime);

    /// Advance to `now`: late misses, slider ends. `cursor` is used for slider follow.
    void update(double now, Vec2 cursor);

    /// A key/touch went down. Returns true if it judged something.
    bool press(int key, double time, Vec2 pos);
    /// A key/touch went up.
    void release(int key, double time);

    std::vector<JudgeEvent> takeEvents();

    /// Decide where a press at `pos` goes. With `aimGate`, presses that miss the next note
    /// are swallowed (the game does not jump), so aim matters for the run, not only the score.
    /// Presses for song-only notes are never forwarded.
    InputRoute route(Vec2 pos, bool aimGate) const;
    /// Index of the earliest note that still needs a press (-1: none).
    long long nextPending() const;

    Beatmap const* map() const { return m_map; }
    ObjectRuntime const& runtime(size_t i) const { return m_rt[i]; }
    /// When object i is due now (its own time, moved by realigns).
    double timeOf(size_t i) const;
    double endTimeOf(size_t i) const;
    /// `t` on object i's own clock (for slider / hold progress when its ends moved).
    double localTime(size_t i, double t) const;
    /// Notes moved so far this attempt.
    int realigns() const { return m_realigns; }
    JudgeStats const& stats() const { return m_stats; }
    size_t firstActive() const { return m_first; }
    bool failed() const { return !m_settings.noFail && m_stats.hp <= 0.0; }
    bool finished() const;

private:
    Beatmap const* m_map = nullptr;
    JudgeSettings m_settings;
    std::vector<ObjectRuntime> m_rt;
    JudgeStats m_stats;
    std::vector<JudgeEvent> m_events;
    size_t m_first = 0;
    int m_realigns = 0;

    void finalize(size_t i, Judgement j, double time, double offset, bool breakCombo);
    void applyRetime(size_t i, double offsetSeconds, bool release);
    void advanceFirst();
};

} // namespace mc
