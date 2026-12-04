# Macro Circles

Turn any level into an osu!-style map. Load a bot macro (GDR2, GDR, xdBot, Mega Hack, TASBot, zBot or text) and the mod builds circles from its clicks and the level's song, then you play them on top of the real level.

- **Your clicks play the level.** Each press goes to the game as a real input, so a missed circle can kill you. Turn on *Macro plays the level* to practise the circles while the bot plays.
- **Timing comes from the level.** How long you have to hit a circle follows how precise that click is in GD: a frame-perfect gets a tight window, a lenient click a wide one. **Measure** finds each click's frame window in the level itself: it replays the macro with that click moved a frame earlier and later until it dies, so you don't need Frame Window Counter. Its files still load too. Early and late get their own windows, and where hitting a note off changes the run (a late ship click flies higher), Measure finds where the next clicks have to go and the next notes move with you. Bot spam the run doesn't need (taps that change nothing, like a wave sliding on a block) is left out; spam that matters stays.
- **See how tight each click is.** A timing bar on the left scrolls every note's hit window down to a line that marks now. Its height is the window: a frame-perfect click is a thin sliver, a lenient one a tall block, with the GD frames you have written beside it and a tick where you hit.
- **Holds become sliders or hold circles**, picked per hold from its length and the song: short holds and busy parts get a hold circle (hold while the ring fills, let go when it is full), longer holds over held sounds get a slider. You can force one kind, or plain taps.
- **Layout difficulty 0–10.** Slider or type a number. 0 keeps circles close with smooth flow, 10 spreads them out with sharp jumps. Timing does not change.
- **osu! controls.** Two rebindable keys (Z / X by default), mouse buttons, and a tablet area editor with live preview, rotation and aspect lock. On mobile, tap the circles.

Open it from the pause menu (the circle button) or from Eclipse's menu.
