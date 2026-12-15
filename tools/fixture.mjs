// UI TEST FIXTURE GENERATOR: NOT A MEASUREMENT.
// Writes two synthetic runs in the target's raw-file format so the replay
// view can be developed before real QNX runs exist. Every file it writes is
// marked "fixture": true, and the UI shows a full-width warning for them.
// Never copy its output into results/.
//
//   node tools/fixture.mjs <out-dir>
import fs from 'node:fs';
import path from 'node:path';

const out = path.resolve(process.argv[2] ?? 'fixture-runs');
fs.mkdirSync(out, { recursive: true });
const M = 1.0, m = 0.25, L = 0.5, g = 9.81, H = 0.0005, K = [-10.667886, -13.4037, -89.635605, -21.829674];
function deriv([, xd, th, thd], F) {
  const s = Math.sin(th), c = Math.cos(th), tmp = (F + m * L * thd * thd * s) / (M + m);
  const thdd = (g * s - c * tmp) / (L * (4 / 3 - m * c * c / (M + m)));
  return [xd, tmp - m * L * thdd * c / (M + m), thd, thdd];
}
function rng(a) { return () => { a |= 0; a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 4294967296; }; }

function run(cond, starve) {
  const r = rng(7), gauss = () => Math.sqrt(-2 * Math.log(r() + 1e-12)) * Math.cos(2 * Math.PI * r());
  let s = [0, 0, 0.03, 0], t = 0, dist = 0, F = 0, lastCmd = 0, lost = null, acts = 0, maxGap = 0;
  const rows = ['t,x,theta,force,disturbance,cmd_gap_ms,acts,ctl_misses,lost'];
  const t0 = 5_000_000_000n, secs = 40;
  for (let k = 0; t < secs; k++) {
    if (k % 10 === 0 && r() > starve(t)) { F = Math.max(-30, Math.min(30, -K.reduce((a, ki, i) => a + ki * s[i], 0))); lastCmd = t; acts++; }
    dist += (-dist / 0.2) * H + Math.sqrt(2 * H / 0.2) * gauss();
    const live = t - lastCmd <= 0.05, f = (live ? F : 0) + dist;
    const k1 = deriv(s, f), k2 = deriv(s.map((v, i) => v + H / 2 * k1[i]), f), k3 = deriv(s.map((v, i) => v + H / 2 * k2[i]), f), k4 = deriv(s.map((v, i) => v + H * k3[i]), f);
    s = s.map((v, i) => v + H / 6 * (k1[i] + 2 * k2[i] + 2 * k3[i] + k4[i]));
    if (Math.abs(s[0]) > 2.4) { s[0] = Math.sign(s[0]) * 2.4; s[1] = 0; }
    if (Math.abs(s[2]) >= Math.PI / 2) { s[2] = Math.sign(s[2]) * Math.PI / 2; s[3] = 0; }
    t += H;
    if (lost == null && Math.abs(s[2]) > 0.5) lost = t;
    if (t > 3) maxGap = Math.max(maxGap, (t - lastCmd) * 1000);
    if (k % 20 === 0) rows.push([t.toFixed(4), s[0].toFixed(5), s[2].toFixed(5), (live ? F : 0).toFixed(4), dist.toFixed(4), ((t - lastCmd) * 1000).toFixed(2), acts, 0, lost == null ? 0 : 1].join(','));
  }
  const id = `${cond}-FIXTURE-s7`, base = path.join(out, id);
  const ns = (sec) => (t0 + BigInt(Math.round(sec * 1e9))).toString();
  fs.writeFileSync(`${base}.csv`, rows.join('\n') + '\n');
  fs.writeFileSync(`${base}.json`, JSON.stringify({ fixture: true, condition: cond, seed: 7, seconds: secs, balanceLost: lost != null, lostAtS: lost,
    maxAbsThetaDeg: 0, maxCmdGapMs: maxGap, acts, ctlMisses: 0, worldStalls: 0, t0Ns: t0.toString() }) + '\n');
  const threadsAt = (sec) => (sec < 3 ? 0 : Math.min(8, 2 + Math.floor((sec - 3) / 3)));
  const keel = cond === 'keel', pool = [], win = [], mon = ['t_s,periods,misses,miss_pct,worst_late_us,ms_since_last_period'];
  for (let n = 1; n <= 8; n++) pool.push(`create,${ns(n <= 2 ? 3 : 3 + (n - 2) * 3)},${n},policy=${cond === 'native-sporadic' ? 'SPORADIC' : 'FIFO'},prio=40`);
  for (let sec = 4; sec <= secs; sec++) { const n = threadsAt(sec); pool.push(`work,${ns(sec)},${n},${Math.round((keel ? 0.6 * 4 : Math.min(n * 0.6, 3.6)) * 1e6)}`); }
  for (let w = 0.25; w <= secs; w += 0.25) {
    const n = threadsAt(w), ai = n === 0 ? 0 : keel ? Math.min(0.6, n * 0.3) : Math.min(0.97, n * 0.3);
    win.push(JSON.stringify({ src: 'keeld', fixture: true, mono: ns(w), mode: keel ? 'keel' : 'observe', windowMs: 250, host: { os: 'FIXTURE', arch: 'x86_64', cpus: 2 }, selfCpu: 0.004,
      groups: [{ name: 'control', role: 'control', cpu: 0.05, threads: 1, policy: 'FIFO' }, { name: 'monitor', role: 'safety', cpu: keel || ai < 0.8 ? 0.1 : 0.02, threads: 1, policy: 'FIFO' },
        { name: 'perception', role: 'ai', cpu: ai, threads: n, policy: keel || cond === 'native-sporadic' ? 'SPORADIC' : 'FIFO', tids: keel && n ? [{ budgetUs: Math.min(9500, Math.round(12000 / n)) }] : [], contract: { share: 0.6 } }],
      contracts: [{ name: 'perception', status: !keel && ai > 0.6 ? 'violated' : 'ok', reason: 'FIXTURE' }] }));
  }
  for (let sec = 1; sec <= secs; sec++) { const miss = !keel && threadsAt(sec) >= (cond === 'control-first' ? 2 : 6) ? (cond === 'control-first' ? 100 : 60) : 0; mon.push(`${sec},${50 - miss / 2},${miss / 2},${miss.toFixed(1)},0,0`); }
  fs.writeFileSync(`${base}.config.txt`, `FIXTURE=1
NCPU=2
BUDGET_US=6000
PERIOD_US=10000
`);
  fs.writeFileSync(`${base}.pool.txt`, pool.join('\n') + '\n');
  fs.writeFileSync(`${base}.keeld.jsonl`, win.join('\n') + '\n');
  fs.writeFileSync(`${base}.monitor.csv`, mon.join('\n') + '\n');
  console.log(`${id}: lost ${lost == null ? 'never' : lost.toFixed(2) + ' s'}`);
}
run('native-sporadic', (t) => (t < 15 ? 0 : t < 18 ? 0.6 : 0.97));
run('keel', () => 0);
run('control-first', () => 0);
