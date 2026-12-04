// A simulated player for the video that keeps the run alive: node fit.js <level> <macro.txt> <result.json> <song.f32> <rate> <out.json> [mapplay options]
// Runs mapplay, plays its inputs in the game, and where the run dies before the macro's own run ends, has the player
// hit the last click before that death dead on (mapplay still=...), until it lives. Each click's window holds on its
// own; offsets piling up (or a drift that kills much later) are what this takes out.
const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');
const { openLevel } = require('./common');
(async () => {
  const [level, macroTxt, result, song, rate, out, ...opts] = process.argv.slice(2);
  // the macro as measured: without the spam the measuring left out
  const dropped = new Set(JSON.parse(fs.readFileSync(result, 'utf8')).entries.filter(e => e.dropped).map(e => e.frame + ':' + e.down));
  const macro = fs.readFileSync(macroTxt, 'utf8').trim().split('\n').map(l => l.split(' ').map(Number))
    .filter(([f, d]) => !dropped.has(f + ':' + d));
  const { browser, page } = await openLevel(level, { full: false });
  const own = await page.evaluate(m => H.replay(m, 1e9).end, macro);
  console.log('the macro itself ends at', own[0], own[1] ? '(dies)' : '');
  const still = [];
  for (let round = 0; round < 80; round++) {
    execFileSync(path.join(__dirname, 'build', 'mapplay'), [macroTxt, result, song, rate, out, ...opts, 'still=' + still.join(',')], { stdio: 'pipe' });
    const data = JSON.parse(fs.readFileSync(out, 'utf8'));
    const end = await page.evaluate(m => H.replay(m, 1e9).end, data.game);
    if (!end[1] || end[0] >= own[0] - 30) {
      console.log(`round ${round}: lives to ${end[0]}; dead on at ${still.length} clicks: ${still.join(',')}`);
      break;
    }
    const offs = new Map(data.offsets.map(([f, d]) => [f, d]));
    let k = -1;
    for (let i = 0; i < macro.length; i++) {
      if (data.game[i][0] >= end[0]) break;
      if ((offs.get(macro[i][0]) || 0) !== 0 && !still.includes(macro[i][0])) k = i;
    }
    if (k < 0) { console.log(`round ${round}: dies at ${end[0]} with nothing left to pin`); break; }
    console.log(`round ${round}: dies at ${end[0]}, input ${macro[k][0]} (${offs.get(macro[k][0])} off) now dead on`);
    still.push(macro[k][0]);
  }
  await browser.close();
})();
