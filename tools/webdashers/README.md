# Window probe on web-dashers

[web-dashers](https://web-dashers.github.io/) is a fan-made browser port of the GD web demo with the main levels. Its physics run at 240 ticks a second like GD's, it has practice checkpoints, and restarting replays exactly. That makes it a stand-in level for the window search (`src/core/WindowProbe`) outside the game. These scripts run it in headless Chromium:

- `harness.js` is injected into the page. It stops Phaser's loop and steps the game one physics tick at a time with `game.headlessStep` (no rendering), feeds the jump button through `kbIsDown`, and saves and loads with the game's checkpoints. In *full* mode a save also keeps every plain field of both players, the block they last landed on, and which orbs, pads and portals were already used (a checkpoint load marks them all unused, so one the player is still touching would go off again), like the mod's GD driver keeps the fields GD's checkpoints leave out. In *plain* mode it uses the checkpoints alone, which lose held buttons and the landing block.
- `adapt.js` adapts a real GD macro (xdBot / gdr JSON with its per-frame positions) to the port. The port's physics are close to GD's but not the same, so the macro plays a while and dies. At each death it first tries the smallest fix, one of the macro's own inputs before the death moved by up to 8 frames, picking the one whose run stays closest to GD's recorded path. If none gets past, a short beam search that follows GD's path replaces that stretch. Every fix is checked with a replay from the start.
- `bot.js` makes a macro with a beam search: per segment of N frames it keeps up to K different player states and tries each with the button held and not held.
- `probe.js` runs the real probe (`wdprobe.cpp`, the same `WindowProbe` the mod uses) against the page, one command per game step over CDP (about 1.2 ms a step).
- `verify.js` checks the probe against brute force: each sampled click moved by every offset and replayed from a restart to the end of the macro's run, and every realign entry replayed the same way.
- `mapplay.cpp` builds the osu! map from a macro, its measured windows and the song the way the mod does, and plays it with a simulated player whose clicks are the level's inputs: each lands a little off, inside the measured window, and the next notes move where the realign tables say. `fit.js` runs it and checks the run in the game; where the player's offsets add up to a death, the click before it is hit dead on instead. `record.js` records the game playing those inputs, frame-exact, and `../preview/render.py --background` draws the overlay on top.
- `check.js` says where a list of inputs' run ends.
- `loadcheck.js` finds the first frame where a save followed straight away by a load changes the run, and which fields differ.

It reaches into the game's internals (`GameScene`, `PracticeMode`, `_respawnFromCheckpoint`), so an update of the site can break it.

```bash
g++ -std=c++23 -O2 -I../../src/core -o build/wdprobe wdprobe.cpp ../../src/core/WindowProbe.cpp ../../src/core/FrameWindows.cpp ../../src/core/Json.cpp ../../src/core/Macro.cpp
```

```bash
node bot.js 1 10000 6 64 sm.json
```

```bash
node probe.js 1 sm.json sm full
```

```bash
node verify.js 1 sm.json sm.result.json 30
```

A real GD macro instead (Blast Processing is level 17 here; `bp.gdr.json` is an xdBot macro with its per-frame positions):

```bash
node adapt.js 17 bp.gdr.json bp.json
```

A long level can be measured in parts at once, each in its own browser, and merged (`from=` / `to=` are frames: only clicks in that range are measured, the rest of the macro still plays):

```bash
node probe.js 17 bp.json bp-a full enough=12 from=0 to=11457
```

```bash
node probe.js 17 bp.json bp-b full enough=12 from=11457
```

```bash
node merge.js bp.result.json bp-a.result.json bp-b.result.json
```

Video (song: the site's `assets/sound/music/StereoMadness.mp3`, decoded with `ffmpeg -i StereoMadness.mp3 -f f32le -ac 1 -ar 44100 sm.f32`):

```bash
g++ -std=c++23 -O2 -I../../src/core -o build/mapplay mapplay.cpp ../../src/core/{MapGenerator,FrameWindows,Json,Macro,SongAnalysis,Judge,InputMap}.cpp
```

```bash
node fit.js 1 sm.macro.txt sm.result.json sm.f32 44100 play.json
```

```bash
node record.js 1 play.json game.mp4
```

```bash
python3 ../preview/render.py play.json StereoMadness.mp3 out.mp4 --background game.mp4 --lead 1
```

Needs Node with `playwright` and its Chromium, ffmpeg, and for the overlay Python with `skia-python` and `numpy`.

## Results

Stereo Madness, a macro from `bot.js` (268 inputs; the probe left out 18 spam inputs the run doesn't need, so 250 were measured): 1650 s, 2.49 M steps, every load exact. 2851 out-of-line runs were followed further and 145 of them died later.

`verify.js` with 30 sampled clicks (15 in the ship): the plain window equals brute force on 27 of 30 clicks, 57 of 60 sides. All 3 that differ are wider than brute force: cube clicks whose runs die about 14 s later, because a landing in this port can shift x for good, which is past the probe's 4 s follow-through. That doesn't happen in GD, where x doesn't depend on the clicks. Every ship window was exact. All 66 realign entries checked survive to the end of the macro.

Blast Processing, a real GD macro (xdBot, 350 inputs, from a public macro collection) put through `adapt.js`: the GD macro plays 30 s of the port's version before dying. Four fixes get it through the whole level: three releases moved by 7 or 8 frames, and one second of ship replaced by a search along GD's path. Measuring its 356 inputs in four parts at once took 43 minutes (147 minutes of browser time, 5.1 M steps). All 356 were measured and every load was exact, after the harness started keeping used orbs, pads and portals. 71 clicks needed the next inputs moved when hit off, 4 have only 2 frames that work, and none of the inputs were spam (it's a human-made macro). Before out-of-line runs were checked narrowest first, 13 of 24 clicks agreed. Which ship offsets die later isn't in order (2 frames off can hit a spike that 1 and 3 miss), and checking the widest first missed those.
