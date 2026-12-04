#pragma once

// Per-click frame windows ("how many frames of leeway does this click have"),
// as produced by the Frame Window Counter mod (c0nscious.frame_window) and the
// NaNDL precision calculator. A 1-frame window at 240 TPS is a frame-perfect.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mc {

/// One of the same player's next inputs, and how far it moves (frames at the set's fps).
struct RealignShift {
    int32_t frame = 0;      // that input's own frame
    bool down = true;       // press or release
    int32_t shift = 0;
};

/// When the click lands `offset` frames off (negative = early), the next inputs move like this
/// to stay alive and in line with the macro.
struct RealignEntry {
    int32_t offset = 0;
    bool exact = false;     // the run comes back exactly in line (otherwise: closest found that survives)
    std::vector<RealignShift> shifts;
};

struct FrameWindowEntry {
    double frame = 0.0;     // frame of the input (may be fractional for sub-frame inputs)
    double window = 1.0;    // leeway in frames at `FrameWindowSet::fps`
    bool player2 = false;
    bool down = true;       // press (true) or release (false)
    bool known = true;      // false when the source marks the window as unset

    // measured in the level (Macro Circles' own measuring); -1 = not known
    int early = -1, late = -1;                // leeway on each side, everything else unchanged
    int earlyRealign = -1, lateRealign = -1;  // ... with the next inputs moved (>= early / late)
    std::vector<RealignEntry> realign;
    // the measuring found the run doesn't need this input (bot spam: without it the run comes straight
    // back in line), so the map leaves it out. Such entries carry no window (known = false).
    bool dropped = false;

    bool hasSides() const { return early >= 0 && late >= 0; }
    RealignEntry const* realignFor(int offset) const;
};

struct FrameWindowSet {
    std::string format;     // "FWC2", "FWCB", "NaNDL JSON"
    double fps = 240.0;
    std::vector<FrameWindowEntry> entries;  // sorted by frame

    bool empty() const { return entries.empty(); }

    /// Window (in frames at `fps`) for an input at `timeSeconds`, matched within
    /// `toleranceSeconds`. Unknown/unset entries are ignored.
    std::optional<double> lookup(double timeSeconds, bool down, bool player2, double toleranceSeconds) const;

    /// The entry itself (same matching as lookup).
    FrameWindowEntry const* lookupEntry(double timeSeconds, bool down, bool player2, double toleranceSeconds) const;

    /// Number of entries with a known window.
    size_t knownCount() const;
};

struct FrameWindowParseResult {
    bool ok = false;
    std::string error;
    FrameWindowSet set;
};

/// Parse .fwc (FWC2 / legacy FWCB), NaNDL calculator .json, or our own MCW1 cache.
FrameWindowParseResult parseFrameWindows(std::span<uint8_t const> data, std::string_view fileName);

/// Serialise to the FWC2 binary layout (used by the example level generator).
std::vector<uint8_t> writeFwc2(FrameWindowSet const& set);

/// Serialise to MCW1: FWC2's data plus the measured sides and realign tables.
std::vector<uint8_t> writeMcw1(FrameWindowSet const& set);

} // namespace mc
