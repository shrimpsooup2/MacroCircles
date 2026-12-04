# Window probe on web-dashers

[web-dashers](https://web-dashers.github.io/) is a fan-made browser port of the GD web demo with the main levels. Its physics run at 240 ticks a second like GD's, it has practice checkpoints, and restarting replays exactly. That makes it a stand-in level for the window search (`src/core/WindowProbe`) outside the game. These scripts run it in headless Chromium:

- `harness.js` is injected into the page. It stops Phaser's loop and steps the game one physics tick at a time with `game.headlessStep` (no rendering), feeds the jump button through `kbIsDown`, and saves and loads with the game's checkpoints. In *full* mode a save also keeps every plain field of both players and the block they last landed on, like the mod's GD driver keeps the fields GD's checkpoints leave out. In *plain* mode it uses the checkpoints alone, which lose held buttons and the landing block.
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
