// Check the probe against brute force: node verify.js <level> <macro.json> <result.json> [clicks to sample] [enough]
// Truth = the click (a tap with its release) moved by d frames, everything else as recorded, replayed from a
// restart to where the macro's own run ends: does it still get there? Realign tables are replayed the same way.
// A side the probe stopped at `enough` (12, the probe's enough=) agrees with any truth that wide or wider.
const fs = require('fs');
const { openLevel } = require('./common');
(async () => {
  const [level, macroFile, resultFile, sampleArg, enoughArg] = process.argv.slice(2);
  const enough = +(enoughArg || 12);
  const res = JSON.parse(fs.readFileSync(resultFile, 'utf8'));
  // the macro as measured: without the spam the probe left out
  const dropped = new Set(res.entries.filter(e => e.dropped).map(e => e.frame + ':' + e.down));
  const macro = JSON.parse(fs.readFileSync(macroFile, 'utf8')).macro.filter(([f, d]) => !dropped.has(f + ':' + d));
  if (dropped.size) console.log(`${dropped.size} spam inputs were left out`);
  const { browser, page } = await openLevel(level);
  const { end, hashes } = await page.evaluate(m => {
    const r = H.replay(m, 1e9, 0, true);
    const byFrame = new Map(r.states.map(st => [st[0] - 1, st[3]]));
    return { end: r.end, hashes: m.map(x => byFrame.get(x[0]) || 0) };
  }, macro);
  const endFrame = end[0];
  const mode = i => (hashes[i] & 1 ? 'ship' : hashes[i] & 8 ? 'wave' : 'cube');
  const byKey = new Map(res.entries.map(e => [e.frame + ':' + e.down, e]));
  // sample: spread over the macro, half of them in ship / wave parts when there are any
  const n = Math.min(+(sampleArg || 30), macro.length);
  const flying = macro.map((x, i) => i).filter(i => mode(i) !== 'cube');
  console.log(`macro: ${macro.length} inputs (${flying.length} in ship / wave), its run ends on frame ${endFrame}`);
  const pick = new Set();
  const nf = Math.min(flying.length, Math.floor(n / 2));
  for (let k = 0; k < nf; k++) pick.add(flying[Math.floor(k * flying.length / nf)]);
  for (let k = 0; pick.size < n && k < n * 4; k++) pick.add(Math.floor(k * macro.length / (n * 4)));
  let agree = 0, cmp = 0, shiftOk = 0, shiftAll = 0, sides = 0, sidesAgree = 0, wider = 0, narrower = 0;
  const same = (p, t) => p === t || (p === enough && t >= enough);
  for (const i of [...pick].sort((a, b) => a - b)) {
    const e = byKey.get(macro[i][0] + ':' + macro[i][1]);
    const t = await page.evaluate(([m, i, e]) => H.truth(m, i, e), [macro, i, endFrame]);
    const shifts = [];
    for (const r of e ? e.realign : []) {
      const ok = await page.evaluate(([m, i, off, sh, en]) => H.checkShift(m, i, off, sh, en), [macro, i, r.offset, r.shifts, endFrame]);
      shifts.push(`${r.offset > 0 ? '+' : ''}${r.offset}${r.exact ? '' : '~'}:${ok ? 'ok' : 'DIES'}`);
      shiftAll++;
      if (ok) shiftOk++;
    }
    if (e) {
      cmp++;
      if (same(e.early, t[0]) && same(e.late, t[1])) agree++;
      for (const [p, q] of [[e.early, t[0]], [e.late, t[1]]]) {
        sides++;
        if (same(p, q)) sidesAgree++;
        else if (p > q) wider++;
        else narrower++;
      }
    }
    console.log(`${String(macro[i][0]).padStart(6)} ${mode(i)} ${macro[i][1] ? 'press  ' : 'release'}  probe ${e ? `${e.early}/${e.late}, moving the next ${e.earlyR}/${e.lateR}` : 'not measured'}  truth ${t[0]}/${t[1]}  ${shifts.join(' ')}`);
  }
  console.log(`plain windows equal to brute force: ${agree} of ${cmp} clicks, ${sidesAgree} of ${sides} sides (${wider} wider, ${narrower} narrower); realign entries that survive: ${shiftOk} of ${shiftAll}`);
  await browser.close();
})();
