// Does a save + immediate load change the run? node loadcheck.js <level> <macro.json> <every N frames> [full|plain]
const fs = require('fs');
const { openLevel } = require('./common');
(async () => {
  const [level, macroFile, every, saveMode] = process.argv.slice(2);
  const macro = JSON.parse(fs.readFileSync(macroFile, 'utf8')).macro;
  const { browser, page } = await openLevel(level, { full: saveMode !== 'plain' });
  const r = await page.evaluate(([m, e]) => H.loadCheck(m, 1e9, e), [macro, +every]);
  console.log(JSON.stringify(r));
  if (r.frame !== undefined) {
    const d = await page.evaluate(([m, at, n]) => H.loadTrace(m, at, n), [macro, r.lastLoadAt, r.frame - r.lastLoadAt + 2]);
    console.log('plain fields that differ after a save + load at', r.lastLoadAt + ':\n  ' + d.join('\n  '));
  }
  await browser.close();
})();
