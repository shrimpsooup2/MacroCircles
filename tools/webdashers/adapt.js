// Adapt a GD macro to web-dashers: node adapt.js <level> <macro.gdr.json> <out.json>
// The port's physics are close to GD's but not the same, so a GD macro plays a while and then dies. At each
// death the smallest fix is looked for first: one of the macro's own inputs shortly before the death moved by a
// few frames, picking the one whose run stays closest to GD's own path (the macro's frameFixes: web-dashers
// draws GD's units twice as big, with the floor at 0 instead of 90). If no single move gets past the death,
// a short beam search that follows GD's path replaces that stretch, and the macro's inputs go on after it.
const fs = require('fs');
const { openLevel } = require('./common');

(async () => {
  const [level, gdrFile, outFile] = process.argv.slice(2);
  const gdr = JSON.parse(fs.readFileSync(gdrFile, 'utf8'));
  let macro = gdr.inputs.filter(i => (i.btn ?? 1) === 1 && !i['2p']).map(i => [i.frame, i.down ? 1 : 0]);
  // GD's path, by frame, in the port's units
  const target = [];
  for (const f of gdr.frameFixes || []) target[f.frame] = 2 * (f.p1.y - 90);
  const lastInput = macro[macro.length - 1][0];
  const { browser, page } = await openLevel(level);
  await page.evaluate(tg => {
    H.target = tg;
    H.scene = () => window._gameScene;
    H.saves = {};
    // run `m` from a save taken at frame `from` (or a restart), up to frame `to`; path error against GD's on the way
    H.runFrom = (save, m, to) => {
      if (save) H.applySave(save); else H.restart();
      const sc = H.scene();
      let i = 0, err = 0, n = 0;
      while (sc._physicsFrame < to) {
        const f = sc._physicsFrame;
        while (i < m.length && m[i][0] < f) i++;
        while (i < m.length && m[i][0] === f) { H.held = !!m[i][1]; i++; }
        const st = H.step(H.held);
        const t = H.target[st[0]];
        if (t !== undefined && t !== null) { err += Math.abs(st[6] - t); n++; }
        if (st[1] || st[2]) return { frame: st[0], dead: !!st[1], won: !!st[2], err: n ? err / n : 0 };
      }
      return { frame: sc._physicsFrame, dead: false, won: false, err: n ? err / n : 0 };
    };
    // a save of the macro's run at frame `at`, kept in the page under that frame (0: a restart)
    H.saveAt = (m, at) => {
      if (at <= 0) { H.saves[0] = null; return true; }
      H.restart();
      const sc = H.scene();
      let i = 0;
      while (sc._physicsFrame < at) {
        const f = sc._physicsFrame;
        while (i < m.length && m[i][0] < f) i++;
        while (i < m.length && m[i][0] === f) { H.held = !!m[i][1]; i++; }
        const st = H.step(H.held);
        if (st[1] || st[2]) return false;
      }
      H.saves[at] = H.makeSave();
      return !!H.saves[at];
    };
    // beam search from a save at frame `from` to frame `to`, seg frames per decision, keeping the K closest to GD's path
    H.guided = (from, to, seg, K, heldAtEnd) => {
      const save = H.saves[from];
      let beam = [{ save, held: save.held, hist: null, frame: from, err: 0 }];
      const sc = H.scene();
      while (beam[0].frame < to) {
        const next = [], seen = new Set();
        for (const b of beam) {
          for (const held of [b.held, !b.held]) {
            H.applySave(b.save);
            let dead = false, err = b.err;
            for (let k = 0; k < seg; k++) {
              const st = H.step(held);
              if (st[1]) { dead = true; break; }
              const t = H.target[st[0]];
              if (t !== undefined && t !== null) err += Math.abs(st[6] - t);
            }
            if (dead) continue;
            const st = H.state();
            const key = st[3] + ':' + held + ':' + st[6].toFixed(1) + ':' + st[7].toFixed(1);
            if (seen.has(key)) continue;
            seen.add(key);
            next.push({ save: H.makeSave(), held, hist: { frame: b.frame, held, prev: b.hist }, frame: sc._physicsFrame, err });
          }
        }
        if (!next.length) return null;
        next.sort((a, b) => a.err - b.err);
        beam = next.slice(0, K);
      }
      const b = beam.find(x => x.held === heldAtEnd) || beam[0];
      const chain = [];
      for (let h = b.hist; h; h = h.prev) chain.push(h);
      chain.reverse();
      const out = [];
      let held = save.held;
      for (const h of chain) if (h.held !== held) { out.push([h.frame, h.held ? 1 : 0]); held = h.held; }
      return { inputs: out, held, err: b.err };
    };
  }, target);

  const heldBefore = (m, f) => { let h = 0; for (const [fr, d] of m) { if (fr >= f) break; h = d; } return h; };
  const log = [];
  let fixes = 0, guided = 0;
  for (let round = 0; round < 400; round++) {
    const r = await page.evaluate(([m, to]) => H.runFrom(null, m, to), [macro, lastInput + 2400]);
    if (r.won || !r.dead) { console.log(`round ${round}: ${r.won ? 'level complete' : 'runs to the end'} on frame ${r.frame}`); break; }
    const D = r.frame;
    console.log(`round ${round}: dies on frame ${D}`);
    let best = null;
    for (const W of [60, 120, 240]) {
      const idx = macro.map((x, i) => i).filter(i => macro[i][0] >= D - W && macro[i][0] < D);
      if (!idx.length) continue;
      const from = Math.max(0, macro[idx[0]][0] - 9);
      if (!(await page.evaluate(([m, at]) => H.saveAt(m, at), [macro, from]))) continue;
      // every single input moved by up to 8 frames (a tap's release with it)
      const tries = [];
      for (const i of idx) for (let d = -8; d <= 8; d++) {
        if (!d) continue;
        const m = macro.map(x => x.slice());
        m[i][0] += d;
        if (m[i][1] && i + 1 < m.length && !m[i + 1][1] && macro[i + 1][0] - macro[i][0] < 36) m[i + 1][0] += d;
        if (m[i][0] <= from || (i > 0 && m[i][0] <= m[i - 1][0]) || (i + 1 < m.length && m[i][0] >= m[i + 1][0] && m[i + 1][0] === macro[i + 1][0])) continue;
        tries.push({ i, d, m });
      }
      const scored = await page.evaluate(([ts, from, to]) =>
        ts.map(t => ({ i: t.i, d: t.d, ...H.runFrom(H.saves[from], t.m, to) })), [tries, from, D + 360]);
      const good = scored.filter(x => x.won || (!x.dead && x.frame >= D + 360));
      if (good.length) {
        good.sort((a, b) => a.err + 0.5 * Math.abs(a.d) - (b.err + 0.5 * Math.abs(b.d)));
        best = good[0];
        best.m = tries.find(t => t.i === best.i && t.d === best.d).m;
        break;
      }
    }
    if (best) {
      fixes++;
      log.push({ frame: macro[best.i][0], down: macro[best.i][1], moved: best.d, deathWas: D });
      console.log(`  moved the ${macro[best.i][1] ? 'press' : 'release'} on ${macro[best.i][0]} by ${best.d > 0 ? '+' : ''}${best.d} (path off by ${best.err.toFixed(1)})`);
      macro = best.m;
      continue;
    }
    // no single move: follow GD's path through it
    let done = false;
    for (const [back, ahead] of [[120, 120], [240, 240], [480, 360]]) {
      const from = Math.max(1, D - back), to = D + ahead;
      if (!(await page.evaluate(([m, at]) => H.saveAt(m, at), [macro, from]))) continue;
      const heldAtEnd = heldBefore(macro, to) === 1;
      const g = await page.evaluate(([from, to, held]) => H.guided(from, to, 2, 96, held), [from, to, heldAtEnd]);
      if (!g) continue;
      const m = macro.filter(x => x[0] < from).concat(g.inputs);
      if (g.held !== heldAtEnd) m.push([to, heldAtEnd ? 1 : 0]);
      for (const x of macro) if (x[0] >= to && !(x[0] === to && m.length && m[m.length - 1][0] === to)) m.push(x.slice());
      // drop repeats (same state twice in a row)
      const clean = [];
      let h = 0;
      for (const x of m.sort((a, b) => a[0] - b[0])) if (x[1] !== h) { clean.push(x); h = x[1]; }
      // a full replay from the start has to get past the old death too
      const check = await page.evaluate(([m, to]) => H.runFrom(null, m, to), [clean, to + 60]);
      if (check.dead && check.frame <= D) { console.log(`  followed GD's path from ${from} to ${to}, but a replay dies on ${check.frame}`); continue; }
      macro = clean;
      guided++;
      log.push({ from, to, guided: g.inputs.length, deathWas: D });
      console.log(`  followed GD's path from ${from} to ${to} (${g.inputs.length} inputs)`);
      done = true;
      break;
    }
    if (!done) { console.log('  no fix found'); break; }
  }
  fs.writeFileSync(outFile, JSON.stringify({ macro, fixes, guided, log }));
  console.log(`${macro.length} inputs, ${fixes} single moves, ${guided} stretches followed`);
  await browser.close();
})();
