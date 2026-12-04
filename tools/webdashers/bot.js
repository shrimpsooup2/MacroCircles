// Make a macro with a beam search: node bot.js <level> <until frame> <segment frames> <beam width> <out.json>
const fs = require('fs');
const { openLevel } = require('./common');
(async () => {
  const [level, target, seg, width, outFile] = process.argv.slice(2);
  const { browser, page } = await openLevel(level);
  await page.evaluate(([seg, k]) => H.beamInit(seg, k), [+seg, +width]);
  const t0 = Date.now();
  let r;
  do {
    r = await page.evaluate(t => H.beamRun(t, 3000), +target);
    console.log(((Date.now() - t0) / 1000).toFixed(0) + 's', JSON.stringify(r));
  } while (!r.done && !r.fail);
  const macro = await page.evaluate(() => H.beamMacro());
  const end = await page.evaluate(m => H.replay(m, 1e9).end, macro);
  console.log('macro:', macro.length, 'inputs; replayed from a restart it ends', JSON.stringify(end));
  fs.writeFileSync(outFile, JSON.stringify({ level: +level, macro, end }));
  await browser.close();
})();
