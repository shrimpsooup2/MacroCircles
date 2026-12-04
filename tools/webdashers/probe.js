// Run the real WindowProbe (build/wdprobe, see README) against the game: node probe.js <level> <macro.json> <out prefix> [full|plain] [wdprobe options]
// full: saves restore the player's fields the checkpoint leaves out (like the mod's GD driver); plain: the game's checkpoints only.
const fs = require('fs');
const path = require('path');
const readline = require('readline');
const { spawn } = require('child_process');
const { openLevel } = require('./common');
(async () => {
  const [level, macroFile, out, saveMode, ...opts] = process.argv.slice(2);
  const macro = JSON.parse(fs.readFileSync(macroFile, 'utf8')).macro;
  fs.writeFileSync(`${out}.macro.txt`, macro.map(([f, d]) => `${f} ${d}`).join('\n') + '\n');
  const { browser, page } = await openLevel(level, { full: saveMode !== 'plain' });
  const cdp = await page.context().newCDPSession(page);
  const ev = async expr => (await cdp.send('Runtime.evaluate', { expression: expr, returnByValue: true })).result.value;
  const child = spawn(path.join(__dirname, 'build', 'wdprobe'), [`${out}.macro.txt`, `${out}.result.json`, ...opts], { stdio: ['pipe', 'pipe', 'inherit'] });
  for await (const line of readline.createInterface({ input: child.stdout })) {
    const [c, a] = line.split(' ');
    const expr = { S: `H.bstep(${a})`, R: 'H.brestart()', V: `H.bsave(${a})`, L: `H.bload(${a})` }[c];
    if (!expr) break;   // Q: done
    child.stdin.write((await ev(expr)) + '\n');
  }
  await browser.close();
})();
