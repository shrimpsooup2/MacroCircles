#pragma once

// osu!-style map generated from a GD macro (+ optional frame windows and song analysis).
// Coordinates use the classic 512x384 playfield; the renderer scales it to the screen.

#include "FrameWindows.hpp"
#include "Macro.hpp"
#include "SongAnalysis.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace mc {

struct Vec2 {
    float x = 0.f, y = 0.f;
    Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
    float length() const;
};
float distance(Vec2 a, Vec2 b);

enum class WindowSource : uint8_t {
    Imported,   // from Frame Window Counter / NaNDL data
    Estimated,  // guessed from the spacing of nearby inputs
    Fixed,      // overall-difficulty based (windows disabled/unknown)
    Song,       // song-only note (no GD click behind it)
};

/// How a GD frame window becomes an osu! 300-window.
/// Logarithmic: 1 frame -> min300, windowRefFrames -> max300, evenly spaced per doubling,
///   so a 2-frame wave and a 4-frame wave still feel different while a 60-frame gap is not absurd.
/// Linear: half the window (the leeway on each side) times windowScale, clamped.
enum class WindowMapping : uint8_t { Logarithmic, Linear };

enum class Pattern : uint8_t { Flow, Zigzag, Polygon, BackForth, Stream };

enum class ObjectKind : uint8_t {
    Circle,   // tap
    Slider,   // hold, follow the ball along a path
    Hold,     // hold circle: press, keep holding while the ring fills, let go when it is full
};

/// What a held GD input (ship, wave, held cube jump...) turns into.
/// Auto picks a slider or a hold circle for each hold from its length and the song.
enum class HoldStyle : uint8_t { Auto, HoldCircle, Slider, Tap };

/// One note that moves when an earlier click lands off (from measured realign tables).
struct TimeShift {
    uint32_t object = 0;
    bool end = false;           // its release (hold / slider end), not its press
    double seconds = 0.0;
};

/// The click landed `offset` frames (240 TPS) off: to stay alive and in line with the macro, the
/// next notes move like this.
struct Retime {
    int offset = 0;             // negative = early
    bool exact = false;         // back exactly in line afterwards (else: the closest that survives)
    std::vector<TimeShift> shifts;
};

struct HitObject {
    double time = 0.0;          // seconds since attempt start (level time)
    double endTime = 0.0;       // == time for circles, release time for sliders / holds
    ObjectKind kind = ObjectKind::Circle;
    bool fromSong = false;      // extra note placed on a strong song onset
    int repeats = 0;            // slider repeats (reverse arrows)

    Vec2 pos;                   // head position
    std::vector<Vec2> path;     // slider path, evenly sampled, path.front() == pos
    std::vector<float> pathLengths;  // cumulative length per path point
    float pathLength = 0.f;

    double w300 = 0.03, w100 = 0.05, w50 = 0.075;  // +- seconds (the early side when the sides differ)
    double w300Late = 0.0, w100Late = 0.0, w50Late = 0.0;  // late side, 0 = same as early
    double releaseWindow = 0.1;                    // +- seconds for slider ends (early side)
    double releaseWindowLate = 0.0;                // late side, 0 = same
    bool judgeRelease = false;  // release timing comes from real frame window data

    int earlyFrames = -1, lateFrames = -1;  // measured GD leeway on each side (240 TPS), -1 unknown
    std::vector<Retime> retime;             // the press lands off: these notes move
    std::vector<Retime> releaseRetime;      // the release does

    double frameWindow = 0.0;   // GD leeway in frames at `windowFps` (0 = unknown)
    double windowFps = 240.0;
    WindowSource windowSource = WindowSource::Fixed;

    int64_t frame = 0;          // macro frame of the press
    uint8_t button = 1;
    bool player2 = false;

    bool newCombo = false;
    int comboNumber = 1;
    int comboColor = 0;
    Pattern pattern = Pattern::Flow;

    float accent = 0.f;         // song onset strength at the click (0..1)
    float intensity = 0.5f;     // song loudness at the click (0..1)
    double beat = -1.0;         // beat-grid position (beats), -1 without tempo

    /// Hit windows for a press `offset` seconds off (late side when positive).
    double hit300(double offset) const { return offset > 0 && w300Late > 0 ? w300Late : w300; }
    double hit100(double offset) const { return offset > 0 && w100Late > 0 ? w100Late : w100; }
    double hit50(double offset) const { return offset > 0 && w50Late > 0 ? w50Late : w50; }
    double lateLimit() const { return w50Late > 0 ? w50Late : w50; }
    double releaseLimit(double offset) const { return offset > 0 && releaseWindowLate > 0 ? releaseWindowLate : releaseWindow; }
    /// The realign entry for a press / release that landed `frames` off (nullptr: none).
    Retime const* retimeFor(int frames, bool release) const;

    bool isSlider() const { return kind == ObjectKind::Slider; }
    bool isHold() const { return kind == ObjectKind::Hold; }
    bool isLong() const { return kind != ObjectKind::Circle; }  // has a press and a release
    /// 0..1 progress of a hold / slider at time t.
    double holdProgress(double t) const;
    /// Slider ball position at time t (head position for circles and holds).
    Vec2 positionAt(double t) const;
    Vec2 endPosition() const;
    double spanDuration() const { return (endTime - time) / static_cast<double>(repeats + 1); }
};

struct GeneratorSettings {
    // which inputs become notes
    bool includePlayer2 = true;
    bool includeMoveButtons = true;     // platformer left/right
    double mergeSeconds = 0.0;          // presses closer than this become one note (min: same frame)

    // hit windows ("the time you have to click is based on the accuracy of the click")
    bool useFrameWindows = true;        // imported FWC/NaNDL windows
    bool realignNotes = true;           // measured windows: move the next notes when a click lands off
    bool estimateMissingWindows = true; // guess the rest from input spacing
    WindowMapping windowMapping = WindowMapping::Logarithmic;
    double windowRefFrames = 24.0;      // log mapping: GD window (in 240 fps frames) that gets max300
    double windowScale = 6.0;           // linear mapping: 300-window = half the GD window * scale
    double min300 = 0.012;              // 1-frame inputs
    double max300 = 0.060;
    double overallDifficulty = 8.0;     // windows for notes without frame data

    // holds (GD has lots of them: ship, wave, held jumps)
    HoldStyle holdStyle = HoldStyle::Auto;
    double holdMinDuration = 0.15;      // shorter holds are plain circles
    double sliderVelocity = 1.0;

    // layout
    double layoutDifficulty = 5.0;      // 0 (close together, smooth) .. 10 (wide, sharp jumps)
    double approachRate = 9.0;
    double circleSize = 4.0;
    double spacing = 1.0;               // extra multiplier on top of layoutDifficulty
    int maxComboLength = 12;
    uint64_t seed = 0;

    // song
    bool useSong = true;
    double songOffset = 0.0;            // song time = level time + songOffset
    bool beatSnapApproach = true;       // circles appear on beats
    bool songNotes = false;             // add notes on strong onsets with no click
    double songNoteMinStrength = 0.65;
    double songNoteMinGap = 0.18;
};

struct Beatmap {
    std::vector<HitObject> objects;
    double approachTime = 0.6;   // seconds a circle is visible before its hit time
    double fadeInTime = 0.4;
    float radius = 36.5f;        // playfield units

    bool songUsed = false;
    double bpm = 0.0;            // song tempo (0 = unknown)
    double beatOffset = 0.0;     // level time of a beat
    int downbeatIndex = 0;

    size_t importedWindows = 0;
    size_t estimatedWindows = 0;
    size_t realignNotes = 0;     // notes whose next notes move when they land off
    size_t thinnedInputs = 0;    // bot spam the measuring found the run doesn't need: left out
    size_t songNotes = 0;
    size_t sliders = 0;
    size_t holds = 0;
    double layoutDifficulty = 5.0;

    double startTime() const { return objects.empty() ? 0.0 : objects.front().time; }
    double endTime() const;
    std::string summary() const;
};

/// Approach (preempt) time in seconds for an osu!-style approach rate.
double approachTimeForAR(double ar);
/// osu! 300-window (± seconds) for a GD frame window given in seconds.
double mapWindow300(double windowSeconds, GeneratorSettings const& s);
/// Circle radius (playfield units) for an osu!-style circle size.
float radiusForCS(double cs);
/// Classic OD hit windows (+- seconds) for 300/100/50.
void windowsForOD(double od, double& w300, double& w100, double& w50);

Beatmap generateBeatmap(
    Macro const& macro,
    FrameWindowSet const* windows,
    SongAnalysis const* song,
    GeneratorSettings const& settings
);

} // namespace mc
