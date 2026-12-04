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

struct FrameWindowEntry {
    double frame = 0.0;     // frame of the input (may be fractional for sub-frame inputs)
    double window = 1.0;    // leeway in frames at `FrameWindowSet::fps`
    bool player2 = false;
    bool down = true;       // press (true) or release (false)
    bool known = true;      // false when the source marks the window as unset
};

struct FrameWindowSet {
    std::string format;     // "FWC2", "FWCB", "NaNDL JSON"
    double fps = 240.0;
    std::vector<FrameWindowEntry> entries;  // sorted by frame

    bool empty() const { return entries.empty(); }

    /// Window (in frames at `fps`) for an input at `timeSeconds`, matched within
    /// `toleranceSeconds`. Unknown/unset entries are ignored.
    std::optional<double> lookup(double timeSeconds, bool down, bool player2, double toleranceSeconds) const;

    /// Number of entries with a known window.
    size_t knownCount() const;
};

struct FrameWindowParseResult {
    bool ok = false;
    std::string error;
    FrameWindowSet set;
};

/// Parse .fwc (FWC2 / legacy FWCB) or NaNDL calculator .json.
FrameWindowParseResult parseFrameWindows(std::span<uint8_t const> data, std::string_view fileName);

/// Serialise to the FWC2 binary layout (used by the example level generator).
std::vector<uint8_t> writeFwc2(FrameWindowSet const& set);

} // namespace mc
