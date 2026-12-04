# Macro Circles

A Geode mod for Geometry Dash 2.2091 that builds an osu!-style map from a bot macro and the level's song, and lets you play it on top of the real level.

## How a run works

1. Open a level, pause, press the circle button (or use the *Macro Circles* tab in Eclipse) and load a macro. The mod remembers it for that level.
2. The map is built from the macro's clicks. If you also load a frame-window file, the hit windows come from it; otherwise they are estimated from how close the clicks are to each other.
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

## Display

Flat circles with a white edge, approach rings, a thin progress line, combo at the bottom left and accuracy at the top right. 300s show nothing; 100 and 50 show a small coloured dot; a miss shows a red X. The key overlay and hit error bar are off by default. *Dim the level* darkens the game under the circles.

## Files

- **Macros:** GDR2 (Eclipse, xdBot, Mega Hack, …), GDR v1 JSON / MessagePack, xdBot JSON, Mega Hack JSON, TASBot JSON, zBot `.zbf`, plain text.
- **Frame windows:** Frame Window Counter `.fwc` and NaNDL calculator JSON.

Frames use the bot clock (Eclipse's `m_currentProgress / 2` at 240 TPS). One-player levels merge the macro's player 1 and player 2 streams, since GD sends both to the same cube.

## Eclipse

If Eclipse is installed, a *Macro Circles* tab has the map popup, the main toggles, a layout difficulty field, the tablet editor and a link to the settings. Eclipse is optional.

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

`src/core` is plain C++ with no Geode dependency. `src/mod` is the Geode part: hooks, input, overlay, popups, FMOD song decoding and Eclipse.

`tools/levelgen` (example level + macro + windows from a song) and `tools/preview/render.py` (renders the overlay to a video outside the game) were used to make the preview videos. `tools/icon/make_icon.py` draws `logo.png`.

## Status

- The core is unit tested (373 checks, under ASan and UBSan).
- The mod compiles for Android64 against Geode 6.1.0 and the 2.2091 bindings. It has **not** been run inside the game yet, so expect to tune things: hook timing, overlay position under unusual camera effects, and tablet edge cases.

## Geode Index

Most of this code was written with an AI assistant. You can build and use it yourself, but the Geode Index does not accept mods whose code is mostly AI-written ([guidelines](https://docs.geode-sdk.org/mods/guidelines/#rejection-rules)). To publish it there, you would need to rewrite it yourself and understand every part of it.
