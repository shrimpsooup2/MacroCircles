#pragma once

// osu!-style cursor mapping: absolute (tablet) and relative (mouse) input to playfield.
//
// Tablet drivers (OpenTabletDriver, Wacom, ...) map the pen to the screen; the game only
// sees an absolute cursor. Like osu!, we let the player choose which part of that input
// space ("tablet area") covers the playfield/screen, with rotation and aspect lock, so a
// small area on the tablet can drive the whole map. Physical sizes are in millimetres so
// the numbers match the tablet's spec sheet and other games' settings.

#include "Beatmap.hpp"

namespace mc {

struct TabletArea {
    double tabletWidth = 152.0;   // full active area of the tablet, mm (default: CTL-472 sized)
    double tabletHeight = 95.0;
    double width = 76.0;          // mapped area, mm
    double height = 47.5;
    double centerX = 76.0;        // centre of the mapped area on the tablet, mm from the top-left
    double centerY = 47.5;
    double rotation = 0.0;        // degrees, clockwise
    bool lockAspect = true;       // keep width/height at the target's aspect ratio
    bool clampToArea = true;      // pen outside the area pins the cursor to the edge
};

enum class MapTarget : uint8_t {
    Screen,     // osu! default: the area covers the whole window
    Playfield,  // the area covers only the 512x384 playfield (more precision)
};

struct InputMapSettings {
    bool tabletMode = false;      // false: cursor follows the mouse pointer (with sensitivity)
    TabletArea area;
    MapTarget target = MapTarget::Screen;
    double mouseSensitivity = 1.0;  // relative mode multiplier (1 = OS cursor)
};

/// Rectangle of the playfield on screen (pixels) and the screen size.
struct ScreenLayout {
    double screenW = 1920, screenH = 1080;
    double fieldX = 384, fieldY = 126, fieldW = 1152, fieldH = 864;  // 512x384 scaled

    Vec2 toPlayfield(double sx, double sy) const;
    Vec2 toScreen(Vec2 p) const;
    /// osu! layout: playfield is 80% of the height, centred, nudged down by 2%.
    static ScreenLayout forScreen(double w, double h);
};

/// Keep the area inside the tablet, apply aspect lock against the target aspect.
TabletArea sanitizeArea(TabletArea a, double targetAspect);

/// Map a normalised absolute input position (0..1 across the tablet / desktop as the driver
/// reports it) to playfield coordinates.
Vec2 mapAbsolute(double nx, double ny, InputMapSettings const& s, ScreenLayout const& layout);

/// Inverse for the settings preview: where a playfield point sits on the tablet (mm).
Vec2 playfieldToTablet(Vec2 p, InputMapSettings const& s, ScreenLayout const& layout);

/// Relative mode: move `cursor` (playfield units) by a pointer delta in screen pixels.
Vec2 mapRelative(Vec2 cursor, double dxPixels, double dyPixels, InputMapSettings const& s, ScreenLayout const& layout);

} // namespace mc
