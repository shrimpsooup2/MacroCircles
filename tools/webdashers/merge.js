// Merge the results of a macro measured in parts (wdprobe from= / to=): node merge.js <out.result.json> <part.result.json>...
// Each part measured its own clicks; spam left out and the stats are the same or add up.
const fs = require('fs');
const [out, ...parts] = process.argv.slice(2);
const rs = parts.map(p => JSON.parse(fs.readFileSync(p, 'utf8')));
const m = { seconds: Math.max(...rs.map(r => r.seconds)), cpuSeconds: rs.reduce((a, r) => a + r.seconds, 0),
  steps: 0, calls: 0, error: rs.map(r => r.error).filter(Boolean).join('; '), targets: rs[0].targets, measured: 0, shortened: 0, stats: {}, entries: [] };
const seen = new Set();
for (const r of rs) {
  m.steps += r.steps;
  m.calls += r.calls;
  m.measured += r.measured;
  m.shortened += r.shortened;
  for (const [k, v] of Object.entries(r.stats)) m.stats[k] = (m.stats[k] || 0) + v;
  for (const e of r.entries) {
    const key = e.frame + ':' + e.down + ':' + (e.dropped ? 1 : 0);
    if (seen.has(key)) continue;
    seen.add(key);
    m.entries.push(e);
  }
}
// the same in every part, not a sum
for (const k of ['thinTries', 'thinned', 'thin', 'baselineFrames', 'deterministic']) m.stats[k] = rs[0].stats[k];
m.entries.sort((a, b) => a.frame - b.frame);
fs.writeFileSync(out, JSON.stringify(m));
console.log(`${parts.length} parts: ${m.measured} of ${m.targets} measured, ${m.steps} steps, ${m.seconds.toFixed(0)} s (${m.cpuSeconds.toFixed(0)} s in all)`);
