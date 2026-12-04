#pragma once

// Bot macro loading. Every supported format is normalised into `Macro`:
// a list of button transitions on integer physics frames at `fps` frames/second.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mc {

struct MacroInput {
    int64_t frame = 0;   // physics frame (Eclipse/GDR convention: m_currentProgress / 2 at 240 TPS)
    uint8_t button = 1;  // 1 = jump, 2 = left, 3 = right (same as PlayerButton)
    bool player2 = false;
    bool down = false;   // true = press, false = release
};

struct Macro {
    std::string format;     // human-readable format name, e.g. "GDR2"
    std::string botName;
    std::string author;
    std::string levelName;
    uint32_t levelId = 0;
    double fps = 240.0;
    bool platformer = false;
    std::vector<MacroInput> inputs;  // sorted by frame (stable)

    double duration() const {
        return inputs.empty() || fps <= 0 ? 0.0 : static_cast<double>(inputs.back().frame) / fps;
    }
    size_t pressCount() const;
};

struct MacroParseResult {
    bool ok = false;
    std::string error;
    Macro macro;
};

/// Parse a macro from raw file bytes. `fileName` is only used as a format hint (extension).
///
/// Supported:
///  - GDR2 binary (.gdr2) - Eclipse, Mega Hack, xdBot, Pathfinder, Click Trainer
///  - GDR v1 JSON (.gdr.json) and MessagePack (.gdr)
///  - xdBot JSON (.json, GDR-style keys)
///  - Mega Hack JSON (.mhr.json)
///  - TASBot JSON (.json with "macro")
///  - zBot (.zbf)
///  - NaNDL calculator JSON (frameWindows[]) - used as a macro when nothing else is loaded
///  - Plain text (.txt): optional "fps N" line, then "frame press|release|1|0 [p2]" per line
MacroParseResult parseMacro(std::span<uint8_t const> data, std::string_view fileName);

/// Serialise to GDR2 (the binary replay format Eclipse, xdBot and others load).
std::vector<uint8_t> writeGdr2(Macro const& macro, std::string const& description = "", uint32_t gameVersion = 22074);

/// Sort inputs by frame (stable) and drop exact duplicates / redundant transitions.
void normalizeInputs(Macro& macro);

/// One-player levels: GD sends both players' inputs to the same cube, and some bots split a
/// click's press and release across the two streams. Fold everything into player 1, keeping a
/// button held while any of the merged streams holds it.
void mergePlayers(Macro& macro);

/// A fingerprint of the inputs and fps (FNV-1a), to tell macros apart when caching.
uint64_t macroHash(Macro const& macro);

/// Lower-cased file extension including compound ones (".gdr.json", ".mhr.json").
std::string macroExtension(std::string_view fileName);

} // namespace mc
