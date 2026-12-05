// Record web-dashers playing a list of inputs, frame-exact: node record.js <level> <play.json> <out.mp4|check>
//   [--size 1920x1080] [--fps 60] [--stop frame] [--shot frame,frame (PNGs only)]
// play.json: mapplay's output ("game": [[frame, down], ...], 240 physics frames a second).
// check: replay without drawing and say where the run ends. Otherwise the game is stepped 240/fps physics
// frames per video frame and drawn after each, so the video's frame k is the level at time k / fps.
const fs = require('fs');
const { spawn } = require('child_process');
const { openLevel } = require('./common');
(async () => {
  const [level, playFile, out, ...rest] = process.argv.slice(2);
  const opt = k => { const i = rest.indexOf(k); return i >= 0 ? rest[i + 1] : null; };
  const [W, Hh] = (opt('--size') || '1920x1080').split('x').map(Number);
  const fps = +(opt('--fps') || 60);
  const per = 240 / fps;
  const inputs = JSON.parse(fs.readFileSync(playFile, 'utf8')).game;
  const { browser, page } = await openLevel(level, { full: false });
  await page.setViewportSize({ width: W, height: Hh });
  await page.waitForTimeout(500);
  const end = await page.evaluate(m => H.replay(m, 1e9).end, inputs);
  console.log('run ends at frame', end[0], end[1] ? '(dies)' : end[2] ? '(level complete)' : '');
  if (out === 'check') { await browser.close(); return; }
  if (end[2]) {
    // completing the level put up its end panel, and a restart leaves it there: load the level afresh
    await page.evaluate(n => H.loadLevel(n), +level);
    await page.waitForFunction(() => H.playing(), null, { timeout: 60000 });
    await page.evaluate(() => { H.takeOver(); H.full = false; });
  }
  // stop drawing a little before the run's own end (no death on screen)
  const stop = +(opt('--stop') || (end[1] ? end[0] - 6 : end[0]));
  await page.evaluate(() => {
    const sc = () => window._gameScene;
    H.recStart = m => { sc()._levelAttempts = 0; H.restart(); H.rec = { m, i: 0 }; H.recDraw(); };   // "Attempt 1"
    H.recDraw = () => {
      const g = sc().sys.game, r = g.renderer;
      r.preRender();
      g.scene.render(r);
      r.postRender();
    };
    H.recStep = (n, stop) => {
      const s = sc(), R = H.rec;
      for (let k = 0; k < n && s._physicsFrame < stop; k++) {
        const f = s._physicsFrame;
        while (R.i < R.m.length && R.m[R.i][0] < f) R.i++;
        while (R.i < R.m.length && R.m[R.i][0] === f) { H.held = !!R.m[R.i][1]; R.i++; }
        H.tick();
      }
      H.recDraw();
      return s._physicsFrame;
    };
    H.recGrab = () => document.querySelector('canvas').toDataURL('image/jpeg', 0.93);
  });
  await page.evaluate(m => H.recStart(m), inputs);
  const shots = opt('--shot');
  if (shots) {
    let f = 0;
    for (const want of shots.split(',').map(Number)) {
      f = await page.evaluate(([n, st]) => H.recStep(n, st), [Math.max(0, want - f), stop]);
      const url = await page.evaluate(() => H.recGrab());
      fs.writeFileSync(`${out}-${want}.jpg`, Buffer.from(url.split(',')[1], 'base64'));
      console.log('frame', f);
    }
    await browser.close();
    return;
  }
  const ff = spawn('ffmpeg', ['-v', 'error', '-y', '-f', 'image2pipe', '-c:v', 'mjpeg', '-r', String(fps), '-i', '-',
    '-vf', `scale=${W}:${Hh}`, '-c:v', 'libx264', '-preset', 'veryfast', '-crf', '14', '-pix_fmt', 'yuv420p', out], { stdio: ['pipe', 'inherit', 'inherit'] });
  const t0 = Date.now();
  let frame = 0, n = 0;
  for (;;) {
    const url = await page.evaluate(() => H.recGrab());
    if (!ff.stdin.write(Buffer.from(url.split(',')[1], 'base64'))) await new Promise(r => ff.stdin.once('drain', r));
    n++;
    if (frame >= stop) break;
    frame = await page.evaluate(([p, st]) => H.recStep(p, st), [per, stop]);
    if (n % 300 === 0) console.log(`${((Date.now() - t0) / 1000).toFixed(0)}s  video frame ${n}, physics frame ${frame}`);
  }
  ff.stdin.end();
  await new Promise(r => ff.on('close', r));
  console.log(`wrote ${out}: ${n} frames at ${fps} fps, physics frames 0..${frame}`);
  await browser.close();
})();
