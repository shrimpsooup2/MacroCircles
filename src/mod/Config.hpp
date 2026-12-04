#pragma once

// Mod settings, read once and refreshed when a setting changes, so hot paths
// (input handlers, per-frame overlay) never touch the settings store.

#include "../core/Beatmap.hpp"
#include "../core/InputMap.hpp"
#include "../core/Judge.hpp"

namespace mcmod {

struct Config {
    // play
    bool macroPlays = false;      // the mod plays the macro, you only play the circles
    bool aimGate = false;         // presses off the next circle don't reach the game
    bool blockGameKeys = true;    // the game's own jump keys / clicks are ignored while a map runs
    bool noFail = true;

    // controls
    bool mouseButtons = true;     // M1 / M2 (and touches) are osu! keys
    mc::InputMapSettings input;   // cursor mode, sensitivity, tablet area

    // map
    mc::GeneratorSettings gen;
    double offsetSeconds = 0.0;   // positive: the player hits late
    bool realignNotes = true;     // a note hit off moves the next notes (measured realign tables)
    bool measureRealign = true;   // measuring also finds those moves
    bool measureThinSpam = true;  // leave out bot spam the run doesn't need
    bool measureSkipDeco = true;  // leave out decoration nothing can point at while measuring

    // display
    float dim = 0.35f;
    bool showHud = true;
    bool showKeys = false;
    bool showErrorMeter = false;
    bool showTimingBar = true;
    bool cursorTrail = true;

    mc::JudgeSettings judge() const;
};

Config const& config();
/// Re-read every setting (called on load and on any setting change).
void reloadConfig();
/// Tablet area lives in saved values (edited by the tablet popup, not the settings page).
void saveTabletArea(mc::TabletArea const& area, mc::MapTarget target);
/// Write the layout difficulty back to the settings page (popup slider).
void setLayoutDifficulty(double value);

} // namespace mcmod
