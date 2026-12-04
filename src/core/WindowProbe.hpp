#pragma once

// Measures each click's frame window by replaying the macro in the game itself.
//
// A frame window (Frame Window Counter / NaNDL) is how many physics frames a click can land on
// and the run still survives; 1 = frame-perfect. Those tools leave it to the player to find by
// hand: retry the click a frame earlier or later in practice and see if they die. This does that
// automatically: play the macro, save the game just before a click, then replay from the save
// with that click moved by -1, +1, -2, +2, ... frames (everything else unchanged) until it dies on
// each side. The surviving frames, counted with the original one, are the window.
//
// Saves are only taken where no button is held, because GD's checkpoints do not restore held
// buttons. A click whose original timing does not survive from the save is left unmeasured.

#include "FrameWindows.hpp"
#include "Macro.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mc {

struct ProbeInput {
    int64_t frame = 0;   // game physics frame (240 TPS) the input is applied on
    uint8_t button = 1;
    bool player2 = false;
    bool down = true;
};

/// The game, as the measurer drives it. One saved state at a time is all it needs.
class ProbeGame {
public:
    virtual ~ProbeGame() = default;
    /// The frame the next step() simulates; its inputs have not been applied yet.
    virtual int64_t frame() const = 0;
    /// Apply `inputs` (all for frame()) and simulate one physics step. false = the game could
    /// not do that (it skipped or repeated a frame, the inputs didn't go in...).
    virtual bool step(std::span<ProbeInput const> inputs) = 0;
    virtual bool dead() const = 0;
    /// The level is over (end reached): counts as surviving.
    virtual bool finished() const = 0;
    /// Remember the current state (replacing the previous one).
    virtual bool save() = 0;
    /// Go back to the remembered state, alive.
    virtual bool load() = 0;
};

struct ProbeSettings {
    int maxShift = 16;        // frames tried on each side; wider windows are reported as 2 * maxShift + 1
    int horizon = 120;        // frames to survive after the latest tried frame
    int followInputs = 2;     // ... and past this many of the inputs that come next (+ 30 frames)
    int maxHorizon = 480;     // cap on the above, in frames after the latest tried frame
    int maxLookback = 480;    // how far before a click the save may be
    int minSurvive = 30;      // if the macro itself dies later on, the click is still measured when
                              // that death is at least this many frames after the latest tried frame
    bool releases = true;     // measure releases too (hold ends)
    int minSave = 2;          // no saves before this frame (the level is still starting up)
};

class WindowProbe {
public:
    explicit WindowProbe(std::vector<ProbeInput> inputs, ProbeSettings settings = {});

    /// Do at most `stepBudget` game steps of work. Returns true once finished.
    bool run(ProbeGame& game, int64_t stepBudget);

    bool done() const { return m_phase == Phase::Done; }
    double progress() const;
    /// Set when the measurement stopped early (the macro itself died, the save did not restore...).
    std::string const& error() const { return m_error; }
    /// Measured windows (fps 240), one entry per measured input.
    FrameWindowSet result() const;

    size_t targetCount() const { return m_targets.size(); }
    size_t measuredCount() const;
    size_t testedCount() const { return m_next; }
    /// Clicks measured against a shorter run because the macro dies later by itself.
    size_t shortenedCount() const;
    int64_t stepsUsed() const { return m_steps; }

private:
    struct Target {
        size_t input = 0;
        int64_t frame = 0;      // original frame
        int64_t lo = 0, hi = 0; // frames it may be moved to
        int64_t save = 0;       // where the replay starts
        int64_t end = 0;        // survive up to here
        bool skip = false;      // no clean save close enough / desynced
        bool shortened = false; // `end` was pulled in to where the macro dies by itself
        bool measured = false;
        int early = 0, late = 0;
    };
    enum class Phase { Advance, Test, Done };

    std::vector<ProbeInput> m_inputs;   // sorted by frame
    std::vector<Target> m_targets;      // sorted by save frame
    ProbeSettings m_settings;

    Phase m_phase = Phase::Advance;
    size_t m_next = 0;                  // target being worked on
    int64_t m_savedFrame = -1;
    int64_t m_steps = 0;
    std::string m_error;

    // current test
    int m_offset = 0;
    bool m_loaded = false;
    bool m_earlyOpen = true, m_lateOpen = true;
    int m_nextEarly = 1, m_nextLate = 1;
    bool m_preferLate = false;
    std::vector<ProbeInput> m_scratch;

    void buildTargets();
    void collect(int64_t frame, Target const* moved, int offset);
    bool pickNextOffset(Target const& t);
    void finishTarget(ProbeGame& game);
    void stop(std::string error);
};

/// A macro's inputs on game frames, the way playback applies them: an input at time
/// frame / fps lands on the first 240 TPS step at or after it.
std::vector<ProbeInput> probeInputs(Macro const& macro);

} // namespace mc
