# Macro Circles

A Geode mod for Geometry Dash 2.2091 (and 2.2081, see [Building](#building)) that builds an osu!-style map from a bot macro and the level's song, and lets you play it on top of the real level.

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

A click's frame window is how many 240 TPS frames it can land on and the run still survives; 1 is frame-perfect. That's what Frame Window Counter and the NaNDL calculator work with, but they leave finding it to you: retry the click a frame early or late in practice and see whether you die. *Measure* does that for every click of the macro, and also finds out what a click that lands off does to the clicks after it.

1. **The macro's own run.** It plays the macro once the way a bot does (inputs go in when `m_currentProgress / 2` reaches their frame), stepping the game by hand behind a cover, muted and with the level hidden. It records the player's state on every frame: position, velocity, game mode, gravity, size, speed and held buttons, for both players in dual.
2. **Bot spam.** Bots spam: a wave or ship part can have a tap or let-go every couple of frames. Each quick tap or let-go (under 0.05 s, next to another that quick) is replayed without it, from a save just before. If the run comes straight back to exactly the macro's (a tap while the wave slides along a block, a re-press of a button that is already held), it did nothing, and the macro is measured, and the map made, without it. Spam that changes the run stays, however fast it is: no click that matters is skipped. Then the macro without it is played once more, and that is the run the rest is measured on. *Leave out bot spam* turns this off.
3. **Saves.** Before each click it saves the game: a practice checkpoint, plus a copy of the player fields GD's checkpoints round or leave out, held buttons included. So a click in the middle of a long ship or wave hold is measured from a save just before it. Clicks in the first two frames replay from a restart instead.
4. **Tries.** From the save it replays with the click moved: +1, −1, +2, −2, … up to ±16 frames, each side until its first death. A *tap* (let go within 0.15 s, the length under which a hold becomes a circle) moves together with its release: a late tap is let go late too. Hold presses and releases (ship, wave, robot holds) are each measured on their own. A side whose tries all come back in line stops once the note's window can't get any wider (12 frames with the default window mapping, never under 8).
5. **Alignment.** Every try is compared with the macro's run. If the player comes back to exactly the macro's state for 4 frames in a row (a cube jump that lands, a ship that bumps the same ceiling), that click doesn't change anything after it: the try stops there, which is what keeps most tries short. If it survives but stays out of line (a ship clicked late flies a little higher from then on), it looks for where the next click now has to be. If it dies, it moves up to the next three clicks of that player to find timings that survive.
6. **Moving the next clicks.** That search tries shifts near the click's own offset first (a late click usually wants a late release), walks towards whatever brings the player closest to the macro's run on the frame the next click comes, saves between clicks and gives up after 20 replays. A drift too small to matter (under 1 unit where the next click comes) is left alone.
7. **Following a drift further.** A try only has to survive a short stretch after the click (half a second, or the next two clicks). A run that stays out of line can still die seconds later, so each try that stayed out of line (and that no new timing brought back) is played on for 4 more seconds, narrowest first, and the window ends before the first one that dies. They are all checked because which ones die isn't in order: in ship, a click 2 frames off can fly into a spike that 1 and 3 frames off miss. A realign entry whose run dies further on is dropped the same way.

Each click ends up with an early and a late side, the same with the next clicks moved, and for each offset that needed it, how far each of the next clicks moves. In play the hit window has separate early and late sides, and when you hit a note N frames off, the next notes move by the measured amounts (*Move notes after off hits*), so the circles keep matching what the level needs. *Measure how notes move* can be turned off to measure only the windows, in about half the time.

While measuring, decoration that nothing can move or point at (no groups) is taken out of the level, so each frame runs faster, and put back afterwards (*Skip decoration while measuring*).

Every save is checked: the frames right after a load have to match the macro's run. If a save doesn't come back exactly, that click is compared with a replay of its own save instead; if that doesn't replay the same way either, only survival counts. If saves with buttons held keep failing, it goes back to saving only where nothing is held. The log lists how each part went.

Presses and releases are both measured. Measured windows are saved per level and macro in the mod's save folder (`windows/*.mcw`) and come back automatically with the same macro. They are used like loaded files.

A 70-second level takes roughly 1–3 minutes, depending on how heavy it is and how many clicks change the run (about half that with *Measure how notes move* off). While it runs, the level is in practice mode and your input is ignored. Attempts, jumps and stats from it are not counted. Pausing cancels.

Before measuring:

- Leave practice mode and turn off start positions: the macro starts at the level's beginning.
- Set Eclipse's bot to *Disabled* (the mod refuses otherwise, since it would press too).
- The macro has to beat the level at 240 TPS. Macros made with a TPS bypass at another rate won't replay. If the macro dies by itself partway, the clicks before that point are kept and the rest are estimated.

## Display

Flat circles with a white edge, approach rings, a thin progress line, combo at the bottom left and accuracy at the top right. 300s show nothing; 100 and 50 show a small coloured dot; a miss shows a red X. The key overlay and hit error bar are off by default. *Dim the level* darkens the game under the circles.

**Timing bar.** A bar on the left shows how tight each click is. A line across its middle is now. Each note's hit window scrolls down to that line as a block, and the block is as tall as the window: a frame-perfect click is a thin sliver, a lenient one a tall block. The early side (the bottom, which reaches the line first) and the late side each get their own size, so a click that can be 5 frames late but only 1 early looks that way. The next note shows its 300, 100 and 50 zones, from bright to faint; later notes show a faint 300 zone. Beside the next note are the GD frames you have (`1f` for frame-perfect, `-2 +5f`, `+-3f`, or `~4f` where the window was estimated), and each press leaves a tick on its note where it landed. The scale is the same on every map (0.16 s each side of the line), so a thin block always means a tight click. It can be turned off under *Timing bar*.

## Files

- **Macros:** GDR2 (Eclipse, xdBot, Mega Hack, …), GDR v1 JSON / MessagePack, xdBot JSON, Mega Hack JSON, TASBot JSON, zBot `.zbf`, plain text.
- **Frame windows:** measured in the level (above), Frame Window Counter `.fwc` and NaNDL calculator JSON.

Frames use the bot clock (Eclipse's `m_currentProgress / 2` at 240 TPS). One-player levels merge the macro's player 1 and player 2 streams, since GD sends both to the same cube.

## Eclipse

If Eclipse is installed, a *Macro Circles* tab has the map popup, *Measure frame windows*, the main toggles, a layout difficulty field, the tablet editor and a link to the settings. Eclipse is optional.

The tab is built from Eclipse's API header, which the Geode CLI puts in `geode-deps/eclipse.eclipse-menu/`: at its root for Eclipse builds for Geode v6, under `include/` for older ones. `src/mod/Eclipse.cpp` looks in both, and CI builds fail if neither is there, so the tab can't drop out of a release unnoticed. Geode's log says whether the tab was added.

If you use *Macro plays the level*, turn Eclipse's own replay off: the mod already plays the macro.

## Building

CI (`.github/workflows/build.yml`) builds every platform with `geode-sdk/build-geode-mod` and runs the core tests. Its artifact, *Build Output*, is the mod for GD 2.2091.

`.github/workflows/build-2081.yml` builds the same source for GD 2.2081: it sets mod.json to Geode v5.11.2 (the last SDK for 2.2081), GD 2.2081 and Eclipse up to 1.9.4 (the last for 2.2081, so the CLI takes its API headers and not 2.2091's), and uploads *Build Output (GD 2.2081)*. `src/mod/Compat.hpp` switches on the SDK's GD version for the few differences: `PlayLayer::init`'s extra argument, v5's paths and text inputs, and player fields that the 2.2081 bindings still call by placeholder names (`m_unk50C` for `m_prevCollisionBottom`...). Two player fields are new in 2.209 and have no 2.2081 counterpart, and one (`m_collidingBetweenSteps`) is only on Android and iOS in 2.2081. On iOS the 2.2081 bindings leave out the `#import` of FMOD's and kazmath's headers that 2.2091's have, so `CMakeLists.txt` includes them into Geode's bindings target for that build.

Locally, with the Geode SDK and CLI installed:

```bash
geode build
```

Core tests (map generator, judge, macro and window parsers, tablet maths) build with the host compiler:

```bash
./tests/run_tests.sh
```

`src/core` is plain C++ with no Geode dependency, including the window search (`WindowProbe`, tested against simulated levels, and against a browser port of GD's physics with `tools/webdashers`). `src/mod` is the Geode part: hooks, input, overlay, popups, FMOD song decoding, Eclipse, and `Measure.cpp`, which drives GD for the window search.

`tools/levelgen` (example level + macro + windows from a song) and `tools/preview/render.py` (renders the overlay to a video outside the game) were used to make the preview videos. `tools/icon/make_icon.py` draws `logo.png`.

## Status

- The core is unit tested (520 checks, under ASan and UBSan).
- The window search was checked against brute force on a browser port of GD's physics (web-dashers, Stereo Madness, 268 inputs): every sampled click moved ±1…16 frames and replayed from a restart to the macro's end. The measured windows match on 57 of 60 sides, every ship window included, and all 66 realign entries survive. The 3 that differ die 14 s later from a drift that GD doesn't have. See `tools/webdashers/README.md`.
- The mod compiles for Android64 against Geode 6.1.0 with the 2.2091 bindings, and against Geode 5.11.2 with the 2.2081 bindings, and CI builds every platform for both. It has **not** been run inside the game yet, so expect to tune things: hook timing, overlay position under unusual camera effects, and tablet edge cases. Measuring checks itself as it goes: it stops with a message if GD doesn't step one frame per update, if inputs don't go in, or if a save loads on the wrong frame. It logs how far GD's own checkpoint was off for the first loads.

## Geode Index

Most of this code was written with an AI assistant. You can build and use it yourself, but the Geode Index does not accept mods whose code is mostly AI-written ([guidelines](https://docs.geode-sdk.org/mods/guidelines/#rejection-rules)). To publish it there, you would need to rewrite it yourself and understand every part of it.
