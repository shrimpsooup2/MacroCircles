// node check.js <level> <play.json> [more play.json ...]: where does each run of inputs end (one browser for all)
const fs = require('fs');
const { openLevel } = require('./common');
(async () => {
  const [level, ...files] = process.argv.slice(2);
  const { browser, page } = await openLevel(level, { full: false });
  for (const f of files) {
    const inputs = JSON.parse(fs.readFileSync(f, 'utf8')).game;
    const end = await page.evaluate(m => H.replay(m, 1e9).end, inputs);
    console.log(f, end[0], end[1] ? 'dies' : end[2] ? 'complete' : 'alive');
  }
  await browser.close();
})();
