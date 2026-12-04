# Macro Circles

A Geode mod for Geometry Dash 2.2091 that builds an osu!-style map from a bot macro and the level's song, and lets you play it on top of the real level.

## How a run works

1. Open a level, pause, press the circle button (or use the *Macro Circles* tab in Eclipse) and load a macro. The mod remembers it for that level.
2. The map is built from the macro's clicks. The hit windows come from each click's frame window: **measure** them in the level (the mod offers to after you load a macro), or load a Frame Window Counter / NaNDL file. Without either they are estimated from how close the clicks are to each other.
3. Play. Every press of an osu! key is judged against the next circle **and** sent to GD as a real input for the player and button that circle came from, with the press's own timestamp, through GD's input queue. Miss a jump and the cube dies.

| Setting | Effect |
| --- | --- |
| Macro plays the level | The mod plays the macro and your presses only score. For practice. |
| Aim matters for the level | Presses that are not on the next circle are not sent to the game. |
| Only osu! keys play | While a map runs, the game's own jump keys and clicks are ignored. |

Song-only notes (*Extra song notes*) are judged but never sent to the game.

### Holds

GD has a lot of holds (ship, wave, held jumps). Each one becomes either a **slider** (follow the ball) or a **hold circle** (press it, keep holding while the ring around it fills, let go when the ring is full). Both judge the release too.

With *Holds become* on **Auto** (the default), the mod picks for each hold:

- **Length** (in beats of the song): under half a beat is always a hold circle, since a slider that short is a stub. Two beats or more is always a slider. Longer holds lean towards sliders.
- **The song**, for the ones in between: a hold over a held sound (few new hits while you hold) leans slider; one over busy drums leans hold circle. A release on the half-beat grid leans slider, an off-beat release leans hold circle. Louder parts get a bit more movement.
- **Runs** of holds close together (ship, wave) keep the same kind, so a section doesn't flip back and forth.

*Hold circle*, *Slider* and *Tap* force one kind for every hold. *Shortest hold* sets how long a press has to be to count as a hold at all. Without the song, Auto goes by length, using a beat estimated from the clicks.

### Layout difficulty

0 to 10, as a slider or a typed number (mod settings, the map popup, or Eclipse). It changes where circles go, not when:

- **Spacing**: about 75 px average jump at 0, about 220 at 5, about 340 at 10.
- **Shape**: 0 is mostly smooth flow. 10 is mostly zig-zags, polygons and back-and-forth jumps with sharp angles.

## Controls

| | Default | |
| --- | --- | --- |
| Key 1 / Key 2 | Z / X | Rebind in the mod settings ("Keys" in the popup). |
| Mouse buttons | on | Left / right click are keys too. While a map runs, a click does not reach GD's own click handling, so pause with Esc. |
| Show / hide circles | F8 | Turns the overlay off and gives the game its normal controls back. |
| Mobile | | Tap the circles (two fingers alternate like two keys). |

### Tablet

Turn on *Tablet mode*, then *Tablet area → Edit*. Set your driver (OpenTabletDriver, Wacom, …) to map the **full** tablet to the monitor the game is on. The editor then works like osu!:

- the tablet's size in mm, the area's size, centre and rotation;
- *Keep screen ratio* locks the area to the screen (or playfield) aspect;
- *Playfield only* maps the area to the 512×384 playfield instead of the whole screen;
- drag the area in the picture; the dot is where your pen is right now.

Typed values apply on Enter or when you leave the field.

## Frame windows

A click's frame window is how many 240 TPS frames it can land on and the run still survives; 1 is frame-perfect. That's what Frame Window Counter and the NaNDL calculator work with, but they leave finding it to you: retry the click a frame early or late in practice and see whether you die. *Measure* does that for every click of the macro:

1. It plays the macro in the level the way a bot does: inputs go in when `m_currentProgress / 2` reaches their frame. It steps the game by hand, one physics step per update and as many as fit in a frame, behind a cover with the sound muted.
2. Before each click it saves the game: a practice checkpoint, plus a copy of the player fields GD's checkpoints round or leave out (the same idea as bots' "practice fix"). It only saves where no button is held, since checkpoints don't keep held buttons.
3. From the save it replays with only that click moved: 0 first (the recording must survive), then −1, +1, −2, +2, … up to ±16 frames. Each side stops at its first death. A replay survives if it gets 0.5 s past the latest frame tried and past the next two clicks. Deaths are caught in `destroyPlayer` and not acted on, like noclip.
4. Window = 1 + frames early + frames late that survived. A click can't cross the same button's neighbouring press or release.

Presses and releases (hold ends) are both measured. Measured windows are saved per level and macro in the mod's save folder (`windows/`) and come back automatically with the same macro. They are used like loaded files.

A 70-second level takes roughly 1–3 minutes, depending on how heavy it is. While it runs, the level is in practice mode and your input is ignored. Attempts, jumps and stats from it are not counted. Pausing cancels.

Before measuring:

- Leave practice mode and turn off start positions: the macro starts at the level's beginning.
- Set Eclipse's bot to *Disabled* (the mod refuses otherwise, since it would press too).
- The macro has to beat the level at 240 TPS. Macros made with a TPS bypass at another rate won't replay. If the macro dies by itself partway, the clicks before that point are kept and the rest are estimated.

## Display

Flat circles with a white edge, approach rings, a thin progress line, combo at the bottom left and accuracy at the top right. 300s show nothing; 100 and 50 show a small coloured dot; a miss shows a red X. The key overlay and hit error bar are off by default. *Dim the level* darkens the game under the circles.

## Files

- **Macros:** GDR2 (Eclipse, xdBot, Mega Hack, …), GDR v1 JSON / MessagePack, xdBot JSON, Mega Hack JSON, TASBot JSON, zBot `.zbf`, plain text.
- **Frame windows:** measured in the level (above), Frame Window Counter `.fwc` and NaNDL calculator JSON.

Frames use the bot clock (Eclipse's `m_currentProgress / 2` at 240 TPS). One-player levels merge the macro's player 1 and player 2 streams, since GD sends both to the same cube.

## Eclipse

If Eclipse is installed, a *Macro Circles* tab has the map popup, *Measure frame windows*, the main toggles, a layout difficulty field, the tablet editor and a link to the settings. Eclipse is optional.

If you use *Macro plays the level*, turn Eclipse's own replay off: the mod already plays the macro.

## Building

CI (`.github/workflows/build.yml`) builds every platform with `geode-sdk/build-geode-mod` and runs the core tests. Locally, with the Geode SDK and CLI installed:

```bash
geode build
```

Core tests (map generator, judge, macro and window parsers, tablet maths) build with the host compiler:

```bash
./tests/run_tests.sh
```

`src/core` is plain C++ with no Geode dependency, including the window search (`WindowProbe`, tested against a simulated level). `src/mod` is the Geode part: hooks, input, overlay, popups, FMOD song decoding, Eclipse, and `Measure.cpp`, which drives GD for the window search.

`tools/levelgen` (example level + macro + windows from a song) and `tools/preview/render.py` (renders the overlay to a video outside the game) were used to make the preview videos. `tools/icon/make_icon.py` draws `logo.png`.

## Status

- The core is unit tested (402 checks, under ASan and UBSan).
- The mod compiles for Android64 against Geode 6.1.0 and the 2.2091 bindings, and CI builds every platform. It has **not** been run inside the game yet, so expect to tune things: hook timing, overlay position under unusual camera effects, and tablet edge cases. Measuring checks itself as it goes: it stops with a message if GD doesn't step one frame per update, if inputs don't go in, or if a save loads on the wrong frame. It logs how far GD's own checkpoint was off for the first loads.

## Geode Index

Most of this code was written with an AI assistant. You can build and use it yourself, but the Geode Index does not accept mods whose code is mostly AI-written ([guidelines](https://docs.geode-sdk.org/mods/guidelines/#rejection-rules)). To publish it there, you would need to rewrite it yourself and understand every part of it.
