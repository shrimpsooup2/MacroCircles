// Injected into web-dashers.github.io (a fan-made browser port of the GD web demo): steps the game
// one 240 Hz physics tick at a time without rendering, saves and loads, and replays macros.
// It reaches into the game's internals (GameScene, PracticeMode), so a site update can break it.
window.H = (() => {
  const H = { held: false, t: 0, dt: 1000 / 240, slots: [] };
  const sc = () => window._gameScene;
  H.ready = () => { const s = sc(); return !!(s && s._level && s._menuActive !== undefined); };
  H.takeOver = () => {
    const s = sc(), g = s.sys.game;
    g.loop.sleep();
    try { g.sound.mute = true; } catch (e) {}
    const a = s._audio;   // no song in headless runs
    for (const k of ['startMusic', 'playEffect', 'startMenuMusic']) if (a && typeof a[k] === 'function') a[k] = () => {};
    if (!H._kb) {
      H._kb = window.kbIsDown;
      window.kbIsDown = a => (a === 'jump' ? H.held : H._kb(a));
    }
    H.t = g.loop.time || 0;
  };
  H.tick = () => { const g = sc().sys.game; H.t += H.dt; g.headlessStep(H.t, H.dt); };
  // load main level n (1-based) like the level select does, then the scene restarts and starts it
  H.loadLevel = n => new Promise(res => {
    const s = sc(), lvl = window.allLevels[n - 1];
    window.currentlevel = lvl;
    s.load.text(lvl[2], 'assets/levels/' + lvl[2].split('_')[1] + '.txt');
    s.load.once('complete', () => { s.game.registry.set('autoStartGame', true); s.scene.restart(); res(true); });
    s.load.start();
  });
  H.playing = () => { const s = sc(); return !!(s && s._level && !s._menuActive && window.settingsMap); };
  H.startLevel = () => {
    const s = sc();
    for (const k of ['_newsPopup', '_updateLogPopup']) { try { s[k]?.destroy?.(); } catch (e) {} s[k] = null; }
    s._instantLevelStart = true;
    s._startGame();
    let n = 0;
    while ((s._slideIn || s._menuActive) && n++ < 5000) H.tick();
    return { n, frame: s._physicsFrame, slide: s._slideIn, menu: s._menuActive };
  };
  H.state = () => {
    const s = sc(), p = s._state, q = s._state2;
    const modes = ['isShip','isBall','isUfo','isWave','isSpider','isRobot','isSwing','isMini','gravityFlipped','onGround','upKeyDown','isDead'];
    let h = 0; modes.forEach((m, i) => { if (p[m]) h |= 1 << i; });
    if (p.isFlying) h |= 1;   // this port calls the ship isFlying
    if (s._isDual) h |= 1 << 20;
    return [s._physicsFrame, p.isDead ? 1 : 0, s._levelWon ? 1 : 0, h, playerSpeedValue(), s._playerWorldX, p.y, p.yVelocity,
            s._isDual ? q.y : 0, s._isDual ? q.yVelocity : 0];
  };
  function playerSpeedValue() { try { return playerSpeed; } catch (e) { return 0; } }
  // one probe step: inputs for this frame (held state after them), then a tick
  H.step = held => { H.held = held; H.tick(); return H.state(); };
  H.restart = () => {
    const s = sc();
    H.held = false;
    s._practicedMode.clearCheckpoints?.();
    if (s._practicedMode.practiceMode) s._practicedMode.togglePracticeMode();
    s._state.isDead = true; // like dying: restart path
    s._restartLevel();
    let n = 0;
    while ((s._slideIn) && n++ < 5000) H.tick();
    return H.state();
  };
  // ---- saves: the game's practice checkpoints, plus (full) every plain field of both players
  const isPrim = v => v === null || typeof v === 'number' || typeof v === 'boolean' || typeof v === 'string';
  function prims(o) {
    const out = {};
    if (!o) return out;
    for (const k of Object.keys(o)) {
      const v = o[k];
      if (isPrim(v)) out[k] = v;
      else if (Array.isArray(v) && v.length < 64 && v.every(isPrim)) out[k] = v.slice();
    }
    return out;
  }
  function apply(o, p) { if (!o) return; for (const k in p) { const v = p[k]; o[k] = Array.isArray(v) ? v.slice() : v; } }
  H.full = true;
  // objects a run changes (orbs, pads, portals, coins: everything that isn't scenery). A checkpoint load
  // marks them all unused again, so one the player is still touching would go off a second time.
  const SCENERY = new Set(['deco', 'solid', 'hazard', 'slope', 'soliddeco']);
  const stateful = () => {
    const L = sc()._level;
    if (H._statefulFor !== L) {
      H._statefulFor = L;
      H._stateful = (L.objects || []).filter(o => o && !SCENERY.has(o.type));
    }
    return H._stateful;
  };
  H.makeSave = () => {
    const s = sc(), pm = s._practicedMode, was = pm.practiceMode;
    pm.practiceMode = true;
    const ok = pm.saveCheckpoint(s._state, s._playerWorldX, s._cameraX, s);
    pm.practiceMode = was;
    if (!ok) return null;
    const cp = pm.checkpoints.pop();
    const spr = pm.checkpointSprites.pop(); try { spr?.destroy?.(); } catch (e) {}
    return { cp, held: H.held, swd: s._spaceWasDown,
      st: H.full ? { p: prims(s._state), q: prims(s._state2), a: prims(s._player), b: prims(s._player2), speed: playerSpeedValue(),
        // object references the checkpoint drops (the block landed on last: x snaps to it)
        refs: [s._player._lastLandObject, s._player2 && s._player2._lastLandObject],
        used: stateful().filter(o => o.activated).map(o => [o, o._activatedByPlayer ? { ...o._activatedByPlayer } : null]),
        keys: [Object.keys(s._state), Object.keys(s._state2)] } : null };
  };
  H.applySave = sl => {
    const s = sc(), pm = s._practicedMode, was = pm.practiceMode;
    pm.checkpoints = [sl.cp]; pm.checkpointSprites = [];
    pm.practiceMode = true;
    s._respawnFromCheckpoint();
    pm.practiceMode = was; pm.checkpoints = [];
    if (sl.st) {
      apply(s._state, sl.st.p); apply(s._state2, sl.st.q); apply(s._player, sl.st.a); apply(s._player2, sl.st.b);
      s._player._lastLandObject = sl.st.refs[0];
      if (s._player2) s._player2._lastLandObject = sl.st.refs[1];
      for (const [o, by] of sl.st.used || []) {
        o.activated = true;
        if (by) o._activatedByPlayer = { ...by };
      }
      // fields the respawn adds that weren't there
      [s._state, s._state2].forEach((o, i) => { const had = new Set(sl.st.keys[i]); for (const k of Object.keys(o)) if (!had.has(k) && isPrim(o[k])) delete o[k]; });
    }
    H.held = sl.held; s._spaceWasDown = sl.swd;
  };
  H.save = slot => { H.slots.length = Math.min(H.slots.length, slot); const sl = H.makeSave(); if (!sl) return false; H.slots[slot] = sl; return true; };
  H.load = slot => { const sl = H.slots[slot]; if (!sl) return false; H.slots.length = slot + 1; H.applySave(sl); return true; };
  // replay a macro ([[frame, down], ...], sorted) from a restart; returns the states of frames [from, to)
  H.replay = (macro, to, from = 0, record = false) => {
    H.restart();
    let i = 0; const out = [];
    const s = sc();
    while (s._physicsFrame < to) {
      const f = s._physicsFrame;
      while (i < macro.length && macro[i][0] < f) i++;
      while (i < macro.length && macro[i][0] === f) { H.held = !!macro[i][1]; i++; }
      const st = H.step(H.held);
      if (record && f >= from) out.push(st);
      if (st[1] || st[2]) break;
    }
    return { end: H.state(), states: out };
  };
  // ---- bridge replies: "ok held frame dead won hash speed x y yv y2 yv2"
  const reply = (ok) => (ok ? 1 : 0) + ' ' + (H.held ? 1 : 0) + ' ' + H.state().join(' ');
  H.bstep = h => { H.held = !!h; H.tick(); return reply(true); };
  H.brestart = () => { H.restart(); H.slots = []; return reply(true); };
  H.bsave = k => reply(H.save(k));
  H.bload = k => reply(H.load(k));
  // ---- ground truth (same rules as the probe: a press let go within 36 frames is a tap, its release
  // moves with it). Move input i by d, others fixed, replay from a restart to `end`.
  H.TAP = 36;
  const tapRelease = (m, i) => (m[i][1] && i + 1 < m.length && !m[i + 1][1] && m[i + 1][0] - m[i][0] < H.TAP ? i + 1 : -1);
  const moveIn = (m, orig, i, d) => {
    const r = tapRelease(orig, i);
    m[i][0] += d; if (r >= 0) m[r][0] += d;
    const last = r >= 0 ? r : i;
    if (m[i][0] < 0) return false;
    if (i > 0 && m[i][0] <= m[i - 1][0]) return false;
    if (last + 1 < m.length && m[last][0] >= m[last + 1][0]) return false;
    return true;
  };
  // got as far as the macro's own run did (that run can end in a death of its own)
  H.reached = (st, end) => !st[1] || st[0] >= end;
  H.survives = (macro, i, d, end) => {
    const m = macro.map(x => x.slice());
    if (!moveIn(m, macro, i, d)) return null;
    const r = H.replay(m, end);
    return H.reached(r.end, end);
  };
  H.truth = (macro, i, end, max = 16) => {
    let early = 0, late = 0;
    for (let d = 1; d <= max; d++) { const ok = H.survives(macro, i, -d, end); if (ok !== true) break; early = d; }
    for (let d = 1; d <= max; d++) { const ok = H.survives(macro, i, d, end); if (ok !== true) break; late = d; }
    return [early, late];
  };
  // a realign entry: input i moved by `offset`, the listed inputs by their shifts
  H.checkShift = (macro, i, offset, shifts, end) => {
    const m = macro.map(x => x.slice());
    if (!moveIn(m, macro, i, offset)) return null;
    for (const [fr, down, sh] of shifts) {
      const j = macro.findIndex(x => x[0] === fr && !!x[1] === !!down);
      if (j < 0) return null;
      const r = tapRelease(macro, j);
      m[j][0] += sh; if (r >= 0) m[r][0] += sh;
    }
    m.sort((a, b) => a[0] - b[0]);
    const r = H.replay(m, end);
    return H.reached(r.end, end);
  };
  // ---- beam bot: keep up to K different states per segment, expand each with held / not held
  H.beamInit = (seg, K) => {
    H.full = true;
    H.restart();
    const s = sc();
    H.bm = { seg, K, beam: [{ save: H.makeSave(), held: false, hist: null, frame: s._physicsFrame, won: false }], segs: 0, nodes: 0 };
  };
  H.beamRun = (target, ms) => {
    const bm = H.bm, s = sc(), t0 = performance.now();
    while (performance.now() - t0 < ms) {
      const front = bm.beam[0];
      if (front.frame >= target || bm.beam.some(b => b.won)) return { done: true, frame: front.frame, segs: bm.segs, nodes: bm.nodes };
      const next = [], seen = new Set();
      for (const b of bm.beam) {
        for (const held of [b.held, !b.held]) {
          H.applySave(b.save);
          let dead = false, won = false;
          for (let k = 0; k < bm.seg; k++) { const st = H.step(held); if (st[1]) { dead = true; break; } if (st[2]) { won = true; break; } }
          bm.nodes++;
          if (dead) continue;
          const st = H.state();
          const key = st[3] + ':' + held + ':' + st[6].toFixed(1) + ':' + st[7].toFixed(1) + ':' + st[8].toFixed(1);
          if (seen.has(key)) continue;
          seen.add(key);
          next.push({ save: won ? null : H.makeSave(), held, hist: { frame: b.frame, held, prev: b.hist }, frame: s._physicsFrame, won, y: st[6] });
          if (won) break;
        }
      }
      bm.segs++;
      if (!next.length) return { fail: true, frame: front.frame, segs: bm.segs, nodes: bm.nodes };
      if (next.length > bm.K) {
        // keep a spread: sort by height, take evenly spaced ones
        next.sort((a, b) => a.y - b.y);
        const pick = [];
        for (let i = 0; i < bm.K; i++) pick.push(next[Math.floor(i * next.length / bm.K)]);
        bm.beam = pick;
      } else bm.beam = next;
    }
    return { frame: bm.beam[0].frame, width: bm.beam.length, segs: bm.segs, nodes: bm.nodes, ms: performance.now() - t0 };
  };
  H.beamMacro = () => {
    const b = H.bm.beam.find(x => x.won) || H.bm.beam[Math.floor(H.bm.beam.length / 2)];
    const chain = [];
    for (let h = b.hist; h; h = h.prev) chain.push(h);
    chain.reverse();
    const macro = [];
    let held = false;
    for (const h of chain) if (h.held !== held) { macro.push([h.frame, h.held ? 1 : 0]); held = h.held; }
    return macro;
  };
  // where does save + immediate load change the run? (every `every` frames, like the bots do)
  H.loadCheck = (macro, to, every) => {
    const a = H.replay(macro, to, 0, true).states;
    H.restart();
    const s = sc();
    let i = 0;
    const snap = () => ({ p: prims(s._state), pl: prims(s._player), x: s._playerWorldX, cam: s._cameraX, camY: s._cameraY });
    let before = null;
    for (let k = 0; k < a.length; k++) {
      const f = s._physicsFrame;
      if (f > 0 && f % every === 0) { before = snap(); const sl = H.makeSave(); if (sl) H.applySave(sl); }
      while (i < macro.length && macro[i][0] < f) i++;
      while (i < macro.length && macro[i][0] === f) { H.held = !!macro[i][1]; i++; }
      const st = H.step(H.held);
      if (JSON.stringify(st) !== JSON.stringify(a[k])) {
        // what differed right after the last load
        return { frame: f, straight: a[k], loaded: st, lastLoadAt: f - (f % every) };
      }
      if (st[1]) break;
    }
    return { same: true, frames: a.length };
  };
  // the plain fields that a save + load changes, right away
  H.loadDiff = (macro, at) => {
    H.replay(macro, at);
    const s = sc();
    const A = { p: prims(s._state), pl: prims(s._player), lvl: prims(s._level), sc: prims(s) };
    const sl = H.makeSave(); H.applySave(sl);
    const B = { p: prims(s._state), pl: prims(s._player), lvl: prims(s._level), sc: prims(s) };
    const out = [];
    for (const g of ['p', 'pl', 'lvl', 'sc']) for (const k of new Set([...Object.keys(A[g]), ...Object.keys(B[g])])) {
      if (JSON.stringify(A[g][k]) !== JSON.stringify(B[g][k])) out.push(g + '.' + k + ': ' + JSON.stringify(A[g][k]) + ' -> ' + JSON.stringify(B[g][k]));
    }
    return out;
  };
  // both ways from `at` (straight / save+load), diffing plain fields each frame for `n` frames
  H.loadTrace = (macro, at, n) => {
    const s = sc();
    const grab = () => ({ p: prims(s._state), pl: prims(s._player), sc: prims(s), lvl: prims(s._level) });
    const run = (withLoad) => {
      H.replay(macro, at);
      if (withLoad) { const sl = H.makeSave(); H.applySave(sl); }
      const out = [];
      let i = macro.findIndex(x => x[0] >= at); if (i < 0) i = macro.length;
      for (let k = 0; k < n; k++) {
        const f = s._physicsFrame;
        while (i < macro.length && macro[i][0] === f) { H.held = !!macro[i][1]; i++; }
        H.step(H.held);
        out.push(grab());
      }
      return out;
    };
    const A = run(false), B = run(true);
    const res = [];
    for (let k = 0; k < n; k++) {
      const d = [];
      for (const g of ['p', 'pl', 'sc', 'lvl']) for (const key of new Set([...Object.keys(A[k][g]), ...Object.keys(B[k][g])])) {
        if (/time|Time|_fps|_anim|_glow|Shake|shake|_orbParticle|_orbGfx|_playTime|_menu|_bg|Tween|_lastSwap|_groundShift|_maxGround|_colorTrigger|_colorDirty|_alphaForce/.test(key)) continue;
        if (JSON.stringify(A[k][g][key]) !== JSON.stringify(B[k][g][key])) d.push(g + '.' + key + ': ' + JSON.stringify(A[k][g][key]) + ' / ' + JSON.stringify(B[k][g][key]));
      }
      res.push((at + k + 1) + ': ' + d.join(', '));
    }
    return res;
  };
  H.runHeld = (pattern, n) => { const out = []; for (let i = 0; i < n; i++) { const st = H.step(pattern(i)); if (st[1] || st[2]) return st; } return H.state(); };
  return H;
})();
