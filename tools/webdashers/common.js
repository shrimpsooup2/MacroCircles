// Open web-dashers in headless Chromium with the harness, on main level `level` (1-based), ready to step.
const { chromium } = require('playwright');
const fs = require('fs');
const path = require('path');

async function openLevel(level, { full = true } = {}) {
  const browser = await chromium.launch();
  const page = await browser.newPage({ viewport: { width: 1280, height: 720 } });
  page.on('pageerror', e => console.log('[page error]', e.message.slice(0, 300)));
  await page.goto('https://web-dashers.github.io/', { waitUntil: 'load', timeout: 60000 });
  await page.addScriptTag({ content: fs.readFileSync(path.join(__dirname, 'harness.js'), 'utf8') });
  await page.waitForFunction(() => H.ready(), null, { timeout: 120000 });
  await page.waitForTimeout(1000);
  await page.evaluate(n => H.loadLevel(n), +level);
  await page.waitForFunction(() => H.playing(), null, { timeout: 60000 });
  await page.evaluate(f => { H.takeOver(); H.full = f; }, full);
  return { browser, page };
}

module.exports = { openLevel };
