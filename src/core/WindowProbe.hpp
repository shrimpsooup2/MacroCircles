#pragma once

// Measures each click's frame window by replaying the macro in the game itself, and how the
// clicks after it have to move when it is off.
//
// A frame window (Frame Window Counter / NaNDL) is how many physics frames a click can land on
// and the run still survives; 1 = frame-perfect. Those tools leave it to the player to find by
// hand: retry the click a frame earlier or later in practice and see if they die. This does that
// automatically, and goes further:
//
//  1. The macro is played once from the start, noting the player's state on every frame
//     ("the macro's own run").
//  2. For each click, the game is saved just before the earliest frame the click could move to,
//     then replayed from the save with the click moved by +1, -1, +2, -2, ... frames, everything
//     else unchanged, until it dies on each side.
//  3. Each replay is compared with the macro's own run frame by frame. Once the player's state
//     matches it again for a few frames (a cube that landed on the same block, a click that only
//     buffered a jump), the rest of the run is the macro's own: the replay stops there, it
//     survives, and the click "keeps the alignment". This is what makes most replays short.
//  4. A moved click that changes the alignment (a late ship or wave click) either still survives
//     with the next clicks on their old frames (it "drifts"), or it dies. In both cases the
//     same player's next few inputs (for a hold: its own release first) are moved too, one at a
//     time, each to the frame that brings the player closest back to the macro's run, until the
//     run is back in line or survives. That is the "realign": if the click is d frames late, the
//     next clicks move by these amounts. The overlay moves its next notes the same way.
//
// Saves keep held buttons where the game can (the GD driver re-presses them and restores the
// player's hold state), so clicks made while another button is held, and releases, are measured
// from right next to them. Whether a load really puts the game back exactly is checked: the
// frames before the moved click must match the macro's run. If they don't, that click is measured
// against a replay of its own save instead, and if held saves keep failing they are dropped.

#include "FrameWindows.hpp"
#include "Macro.hpp"

#include <array>
#include <coroutine>
#include <cstdint>
#include <limits>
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

/// What the player's state looks like on a frame, to tell whether two runs are in the same place.
struct Fingerprint {
    uint64_t hash = 0;                // discrete state: game mode, gravity, size, on ground...
    std::array<double, 8> values{};   // continuous state, scaled so differences add up to "units off"
};

/// Same state (hash equal, every value within `tolerance`, relative to its size).
bool fingerprintsMatch(Fingerprint const& a, Fingerprint const& b, double tolerance);
/// How far apart two states are (sum of the value differences; a different hash adds 1000).
double fingerprintDistance(Fingerprint const& a, Fingerprint const& b);

/// The game, as the measurer drives it.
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
    /// The player state now (both players).
    virtual Fingerprint fingerprint() const = 0;
    /// Back to the start of the level, nothing held, every save dropped. frame() is then the
    /// same every time (0, or 1 where the game reads inputs a frame after its counter).
    virtual bool restart() = 0;
    /// Save the current state in `slot`, dropping the saves in `slot` and above first.
    virtual bool save(int slot) = 0;
    /// Go back to the state in `slot`, alive, dropping the saves above it.
    virtual bool load(int slot) = 0;
    /// Saves keep held buttons. If not, saves are only taken where nothing is held.
    virtual bool keepsHeldButtons() const { return false; }
    /// How many saves it can keep at once.
    virtual int maxSlots() const { return 4; }
};

struct ProbeSettings {
    int maxShift = 16;        // frames tried on each side
    int enoughShift = 0;      // a side whose tries all come back in line stops here: the map's window
                              // can't get any wider (0 = go to maxShift)
    int horizon = 120;        // a moved click must survive this many frames after the latest tried frame
    int followInputs = 2;     // ... and past this many of the inputs that come next (+ 30 frames)
    int maxHorizon = 480;     // cap on the above, in frames after the latest tried frame
    int minSurvive = 30;      // if the macro itself dies later on, the click is still measured when
                              // that death is at least this many frames after the latest tried frame
    // only clicks on frames in [onlyFrom, onlyTo) are measured (the rest of the macro still plays): a
    // long level can be split over several runs
    int64_t onlyFrom = 0, onlyTo = INT64_MAX;
    int driftHorizon = 960;   // a run that stays out of line (no new timing brings it back) must also
                              // survive this many frames past the horizon: it can die seconds later
    bool releases = true;     // measure releases too (hold ends)
    // bot spam (wave, ship): a tap or a let-go of the jump button shorter than spamGap frames, next to
    // another that short, is left out when the run without it comes straight back in line (it did
    // nothing). Spam that changes the run stays, however fast.
    bool thin = true;
    int spamGap = 12;         // 0.05 s
    int tapFrames = 36;       // a press let go sooner than this is a tap: its release moves with it
                              // (the player times the click, not the let-go; 0.15 s, like the map's holds)
    int minSave = 2;          // clicks closer than this to the start are replayed from a restart
    int maxLookback = 480;    // without held saves: how far before a click the save may be

    // alignment
    bool compare = true;      // compare replays with the macro's own run (early stops, realign)
    int converge = 4;         // frames in a row that must match the macro's run to call it back in line
    double tolerance = 1e-9;  // relative, for those matches
    int verifyFrames = 2;     // saves go this many frames before the earliest tried frame, so loads get checked
    bool realign = true;      // when a moved click dies, look for new timings of the next inputs
    bool refine = true;       // ... and when it survives out of line, to tell where they moved to
    int realignInputs = 3;    // how many of the same player's next inputs may move
    int refineInputs = 1;     // ... when the click survives anyway (just the next one)
    int realignSlack = 3;     // they move by up to |offset| + this many frames
    int maxFollowGap = 480;   // only inputs this close after the click
    int maxReplays = 20;      // replays per search
    int minSlotGap = 24;      // intermediate saves only when they skip at least this many frames
    int settle = 30;          // judge a search's alignment this many frames after its last moved input
    double goodError = 1.0;   // this close to the macro's run (fingerprint distance) is close enough:
                              // a drift this small needs no new timings, a guess this good is taken
    double maxRestartFactor = 2.0;  // restarts to get back onto the macro's run, in run lengths
};

/// Counts, for the log and the "done" message.
struct ProbeStats {
    size_t aligned = 0;        // clicks whose every surviving timing came back in line
    size_t drifting = 0;       // ... some survive out of line
    size_t realigned = 0;      // ... some only survive with the next inputs moved
    size_t searches = 0, searchesFound = 0;
    size_t heldSaves = 0, cleanSaves = 0, restartSaves = 0;
    size_t exactLoads = 0, inexactLoads = 0;
    size_t localReferences = 0;  // clicks compared with a replay of their own save
    size_t replays = 0;
    int64_t baselineFrames = 0;
    // where the steps went
    int64_t baselineSteps = 0, advanceSteps = 0, plainSteps = 0, rescueSteps = 0, refineSteps = 0, localSteps = 0;
    int64_t resyncSteps = 0;
    int64_t checkSteps = 0;      // replaying saves unchanged, to check them where a try died or drifted
    size_t lateMismatches = 0;   // saves that matched at first and went another way later
    int64_t driftSteps = 0;      // following out-of-line runs past the horizon
    size_t thinTries = 0, thinned = 0;   // spam taps / let-gos tried without, inputs left out
    int64_t thinSteps = 0;
    size_t driftChecks = 0, driftDeaths = 0;   // ... how many, and how many died further on
    bool heldSavesDropped = false;
    bool deterministic = true;   // the game played the macro the same way twice
};

class WindowProbe {
public:
    explicit WindowProbe(std::vector<ProbeInput> inputs, ProbeSettings settings = {});
    ~WindowProbe();
    WindowProbe(WindowProbe const&) = delete;
    WindowProbe& operator=(WindowProbe const&) = delete;

    /// Do at most `stepBudget` game steps of work. Returns true once finished.
    bool run(ProbeGame& game, int64_t stepBudget);

    bool done() const { return m_finished; }
    /// Still playing the macro once through, before measuring.
    bool recordingBaseline() const { return m_inBaseline; }
    bool thinning() const { return m_thinning; }
    double progress() const;
    /// Set when the measurement stopped early (the macro itself died, the save did not restore...).
    std::string const& error() const { return m_error; }
    /// Measured windows (fps 240), one entry per measured input, with realign tables.
    FrameWindowSet result() const;

    size_t targetCount() const { return m_targets.size(); }
    size_t measuredCount() const;
    size_t testedCount() const { return m_next; }
    /// Clicks measured against a shorter run because the macro dies later by itself.
    size_t shortenedCount() const;
    int64_t stepsUsed() const { return m_steps; }
    ProbeStats const& stats() const { return m_stats; }

    // ---- internals, public for the planner's helpers
    struct Reference {
        int64_t start = 0;
        std::vector<Fingerprint> frames;
        Fingerprint const* at(int64_t f) const {
            if (f < start || f - start >= static_cast<int64_t>(frames.size())) return nullptr;
            return &frames[static_cast<size_t>(f - start)];
        }
        void put(int64_t f, Fingerprint const& fp);
        void reset(int64_t s) { start = s; frames.clear(); }
    };
    struct Move {
        size_t input = 0;
        int64_t frame = 0;
    };
    static constexpr int kNoLoad = -2;
    static constexpr int kRestart = -1;
    static constexpr int64_t kNever = std::numeric_limits<int64_t>::max() / 4;
    struct Replay {
        int load = kNoLoad;             // slot to load first (kRestart: restart the level)
        int64_t loadFrame = -1;         // the frame that must land on (-1: don't check)
        std::vector<Move> moves;        // inputs played on other frames
        int64_t stopAt = 0;             // survived once this frame is reached
        Reference const* ref = nullptr; // compare with this run
        int64_t verifyUntil = -1;       // frames up to here must match it (the load was exact)
        int64_t convergeFrom = kNever;  // from here on, matching it for `converge` frames ends the replay
        int64_t errorAt = -1;           // note the distance to it on this frame
        Reference* record = nullptr;    // write the states here
        int64_t saveAt = -1;            // save on reaching this frame...
        int saveSlot = -1;              // ... in this slot
        std::vector<size_t> drop;       // inputs not played this time
    };
    enum class Outcome : uint8_t { Died, Ended, Survived, Converged, Mismatch, Fault };
    struct ReplayResult {
        Outcome outcome = Outcome::Fault;
        int64_t frame = 0;
        double error = -1.0;   // distance at errorAt (-1: not reached)
        int64_t verified = -1; // last frame that matched in the verify range
    };
    struct ReplayAwaiter {
        WindowProbe* probe;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<>) const noexcept {}
        ReplayResult await_resume() const noexcept { return probe->m_result; }
    };
    struct Plan;

private:
    struct Target {
        size_t input = 0;
        int64_t frame = 0;      // original frame
        int64_t lo = 0, hi = 0; // frames it may be moved to
        size_t carry = SIZE_MAX; // a tap's release, moved along with it
        int64_t carryFrame = 0;
        int64_t save = 0;       // where the replays start (0 = from a restart)
        int64_t end = 0;        // survive up to here
        int64_t driftEnd = 0;   // ... and up to here when the run stays out of line
        bool skip = false;      // can't be measured
        bool shortened = false; // `end` was pulled in to where the macro dies by itself
        bool measured = false;
        bool aligned = false, drifting = false, realigned = false;
        int early = 0, late = 0;                 // plain window sides
        int earlyRealign = 0, lateRealign = 0;   // with the next inputs moved
        std::vector<RealignEntry> realign;
    };

    std::vector<ProbeInput> m_inputs;   // sorted by frame (without the spam left out)
    std::vector<ProbeInput> m_dropped;  // spam left out
    std::vector<char> m_dropMask;       // while thinning: inputs of m_inputs left out so far
    std::vector<Target> m_targets;      // sorted by save frame
    ProbeSettings m_settings;
    // held state at the start of each distinct input frame's successor
    std::vector<int64_t> m_frames;
    std::vector<bool> m_cleanAfter;

    // planner
    std::coroutine_handle<> m_plan;
    ProbeGame* m_game = nullptr;
    bool m_finished = false;
    bool m_inBaseline = true;
    bool m_thinning = false;
    size_t m_next = 0;
    std::string m_error;
    std::string m_note;                 // reported at the end (the macro dies by itself...)
    int64_t m_steps = 0;
    int64_t m_budget = 0;
    int64_t m_progressFrame = 0;
    int64_t m_baselineLimit = 1;
    ProbeStats m_stats;

    Reference m_base, m_local;
    int64_t m_startFrame = -1;          // frame() right after a restart
    bool m_lineageExact = false;        // the game is on the macro's own run
    bool m_canResync = true;
    bool m_heldSaves = false;
    bool m_replan = false;
    size_t m_heldExact = 0, m_heldInexact = 0;

    // executor
    Replay m_replay;
    ReplayResult m_result;
    bool m_replayActive = false;
    bool m_replayStarted = false;
    bool m_replaySaved = false;
    int m_convergeRun = 0;
    std::vector<ProbeInput> m_scratch;

    void buildTargets();
    /// Spam taps / let-gos to try without: pairs of the jump button's inputs, in frame order.
    std::vector<std::pair<size_t, size_t>> spamCandidates() const;
    /// The latest frame <= limit at whose start nothing is held (m_dropMask applied).
    int64_t thinCleanBefore(int64_t limit) const;
    void planSaves(size_t from);
    bool heldAt(int64_t frame) const;
    int64_t cleanSaveAtOrBefore(int64_t limit) const;
    void fitTargets(int64_t baseEnd, bool died);

    Plan plan();
    ReplayAwaiter replay(Replay r);
    bool stepReplay(ProbeGame& game);
    bool finishReplay(Outcome outcome, int64_t frame);
    bool fault(std::string message);
    void collect(int64_t frame, std::vector<Move> const& moves, std::vector<size_t> const& drop);
    void noteLoad(bool held, bool exact);

    friend class RealignSearch;
};

/// A macro's inputs on game frames, the way playback applies them: an input at time
/// frame / fps lands on the first 240 TPS step at or after it.
std::vector<ProbeInput> probeInputs(Macro const& macro);

} // namespace mc
