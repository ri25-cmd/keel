// KEEL physical plant: a real-time cart-pole simulation the QNX controller must balance.
//
// Nothing here decides the outcome. The pole stays up only while force commands
// keep arriving from keel_ctl on QNX; if they stop, arrive late or arrive stale,
// the physics responds to exactly that. The disturbance is a seeded random
// process, so every condition sees the same forces.
//
//   node plant.mjs [--ctl 127.0.0.1:7401] [--http 8080] [--seed 7]
//
// UDP 7400  <- force commands from keel_ctl (48-byte KCM1)
// UDP 7401  -> state to keel_ctl (48-byte KST1), 200 Hz
// UDP 7402  <- JSON telemetry lines from keeld / keelprobe on QNX
// UDP 7403  <- keel_plant telemetry, with --remote
// HTTP      -> workstation UI, Server-Sent Events stream, control API
//
// --remote: the plant runs on the QNX target (qnx/keel_plant.c) and this
// process only displays it. No physics runs here, and nothing here can affect
// the experiment. This is the configuration used for every recorded result.
import dgram from 'node:dgram';
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const args = Object.fromEntries(process.argv.slice(2).reduce((a, v, i, all) =>
  (v.startsWith('--') ? a.concat([[v.slice(2), all[i + 1]]]) : a), []));
const [CTL_HOST, CTL_PORT] = (args.ctl ?? '127.0.0.1:7401').split(':');
const HTTP_PORT = Number(args.http ?? 8080);
const RESULTS = path.resolve(HERE, '..', 'results');
const REMOTE = 'remote' in args;
let remote = null, remoteAt = 0;

// ---- physical model (same constants as tools/lqr.py) ---------------------
const M = 1.0, m = 0.25, L = 0.5, g = 9.81;
const TRACK = 2.4;                    // end stops, metres
const FORCE_MAX = 30;                 // actuator saturation, N
const WATCHDOG_S = 0.050;             // drive releases force if commands stop
const H = 0.0005;                     // integration step (2 kHz)
const STATE_PERIOD = 0.005;           // state stream to controller (200 Hz)
const LOST_RAD = 0.5;                 // beyond ~29 deg the force limit cannot recover

function deriv(s, F) {
  const [, xd, th, thd] = s;
  const sin = Math.sin(th), cos = Math.cos(th);
  const tmp = (F + m * L * thd * thd * sin) / (M + m);
  const thdd = (g * sin - cos * tmp) / (L * (4 / 3 - m * cos * cos / (M + m)));
  const xdd = tmp - m * L * thdd * cos / (M + m);
  return [xd, xdd, thd, thdd];
}

function rk4(s, F, h) {
  const k1 = deriv(s, F);
  const k2 = deriv(s.map((v, i) => v + h / 2 * k1[i]), F);
  const k3 = deriv(s.map((v, i) => v + h / 2 * k2[i]), F);
  const k4 = deriv(s.map((v, i) => v + h * k3[i]), F);
  return s.map((v, i) => v + h / 6 * (k1[i] + 2 * k2[i] + 2 * k3[i] + k4[i]));
}

// Seeded RNG so "identical conditions" is literally true across runs.
function mulberry32(a) {
  return () => {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
function gauss(rng) {
  return Math.sqrt(-2 * Math.log(rng() + 1e-12)) * Math.cos(2 * Math.PI * rng());
}

// ---- simulation state ----------------------------------------------------
const SEED = Number(args.seed ?? 7);
let sim;
function resetSim(reason = 'reset') {
  sim = {
    t: 0, s: [0, 0, 0.03, 0], force: 0, dist: 0, rng: mulberry32(SEED),
    lastCmdWall: -Infinity, lastCmd: null, stateSeq: 0, lastStateT: -1,
    lost: false, lostAt: null, cmds: [], seqSent: new Map(),
  };
  events.push({ t: 0, kind: reason });
  return sim;
}
let events = [];
let condition = 'unlabelled';
let telemetry = null, telemetryAt = 0;
let recorder = null;
resetSim();

// ---- UDP ---------------------------------------------------------------------
const ctlSock = dgram.createSocket('udp4');
ctlSock.on('message', (buf) => {
  if (buf.length < 48 || buf.readUInt32LE(0) !== 0x314D434B) return;
  const now = performance.now() / 1000;
  const cmd = {
    stateSeq: buf.readUInt32LE(4), cycle: buf.readUInt32LE(8), misses: buf.readUInt32LE(12),
    u: buf.readDoubleLE(16), releaseLateNs: Number(buf.readBigUInt64LE(24)),
    cpuNs: Number(buf.readBigUInt64LE(32)), periodUs: buf.readUInt32LE(40),
    hasState: buf.readUInt32LE(44) === 1, wall: now,
  };
  const sentAt = sim.seqSent.get(cmd.stateSeq);
  cmd.ageMs = sentAt !== undefined ? (now - sentAt) * 1000 : null;  // sense -> actuate
  sim.lastCmdWall = now;
  sim.lastCmd = cmd;
  if (cmd.hasState) sim.force = Math.max(-FORCE_MAX, Math.min(FORCE_MAX, cmd.u));
  sim.cmds.push(now);
});
ctlSock.bind(7400);

const telSock = dgram.createSocket('udp4');
telSock.on('message', (buf) => {
  try {
    telemetry = JSON.parse(buf.toString('utf8'));
    telemetryAt = performance.now() / 1000;
    recorder?.tel.push({ t: sim.t, ...telemetry });
  } catch { /* malformed lines are ignored, and visible as stale telemetry */ }
});
telSock.bind(7402);

function sendState(now) {
  const b = Buffer.alloc(48);
  b.writeUInt32LE(0x3154534B, 0);
  b.writeUInt32LE(++sim.stateSeq, 4);
  b.writeBigUInt64LE(BigInt(Math.round(sim.t * 1e9)), 8);
  const noise = [0.0005, 0.002, 0.001, 0.004];   // sensor noise (m, m/s, rad, rad/s)
  for (let i = 0; i < 4; i++) b.writeDoubleLE(sim.s[i] + noise[i] * gauss(sim.rng), 16 + 8 * i);
  sim.seqSent.set(sim.stateSeq, now);
  if (sim.seqSent.size > 400) sim.seqSent.delete(sim.stateSeq - 400);
  ctlSock.send(b, Number(CTL_PORT), CTL_HOST);
}

// ---- real-time loop --------------------------------------------------------
let wall0 = performance.now() / 1000, simAtWall0 = 0;
function tick() {
  const now = performance.now() / 1000;
  const target = simAtWall0 + (now - wall0);
  // If the host itself stalls badly, do not fast-forward physics: re-anchor.
  if (target - sim.t > 0.25) { wall0 = now; simAtWall0 = sim.t; events.push({ t: sim.t, kind: 'host-stall' }); return; }
  while (sim.t + H <= target) {
    // Band-limited random disturbance (Ornstein-Uhlenbeck, sigma ~1 N, tau 0.2 s).
    sim.dist += (-sim.dist / 0.2) * H + 1.0 * Math.sqrt(2 * H / 0.2) * gauss(sim.rng);
    const live = now - sim.lastCmdWall <= WATCHDOG_S;
    const F = (live ? sim.force : 0) + sim.dist;
    sim.s = rk4(sim.s, F, H);
    if (sim.s[0] > TRACK) { sim.s[0] = TRACK; sim.s[1] = Math.min(0, sim.s[1]); }
    if (sim.s[0] < -TRACK) { sim.s[0] = -TRACK; sim.s[1] = Math.max(0, sim.s[1]); }
    if (Math.abs(sim.s[2]) >= Math.PI / 2) { sim.s[2] = Math.sign(sim.s[2]) * Math.PI / 2; sim.s[3] = 0; }
    sim.t += H;
    if (!sim.lost && Math.abs(sim.s[2]) > LOST_RAD) {
      sim.lost = true; sim.lostAt = sim.t;
      events.push({ t: sim.t, kind: 'balance-lost' });
    }
    if (sim.t - sim.lastStateT >= STATE_PERIOD - 1e-9) { sim.lastStateT = sim.t; sendState(now); }
  }
}
if (!REMOTE) setInterval(tick, 1);
if (REMOTE) {
  const plantSock = dgram.createSocket('udp4');
  plantSock.on('message', (buf) => {
    try { remote = JSON.parse(buf.toString('utf8')); remoteAt = performance.now() / 1000; } catch { /* ignored */ }
  });
  plantSock.bind(7403);
}

// ---- measurement window for the UI and the recorder --------------------------
function snapshot() {
  const now = performance.now() / 1000;
  if (REMOTE) {
    return remote && { ...remote, plantAgeMs: (now - remoteAt) * 1000,
      telemetry: telemetry && { ...telemetry, ageMs: (now - telemetryAt) * 1000 } };
  }
  sim.cmds = sim.cmds.filter((w) => now - w <= 2.0);
  const c = sim.lastCmd;
  return {
    t: sim.t, x: sim.s[0], xd: sim.s[1], th: sim.s[2], thd: sim.s[3],
    force: now - sim.lastCmdWall <= WATCHDOG_S ? sim.force : 0, dist: sim.dist,
    lost: sim.lost, lostAt: sim.lostAt,
    cmdRate: sim.cmds.filter((w) => now - w <= 1.0).length,   // commands received in the last second
    pulses: sim.cmds.map((w) => Math.round((now - w) * 10000) / 10),  // ms ago, last 2 s
    cmdGapMs: Number.isFinite(sim.lastCmdWall) ? (now - sim.lastCmdWall) * 1000 : null,
    ctl: c && { cycle: c.cycle, misses: c.misses, ageMs: c.ageMs, releaseLateUs: c.releaseLateNs / 1000,
                cpuUs: c.cpuNs / 1000, periodUs: c.periodUs },
    condition, seed: SEED,
    telemetry: telemetry && { ...telemetry, ageMs: (now - telemetryAt) * 1000 },
  };
}

// ---- HTTP: UI, live stream, control ----------------------------------------
const clients = new Set();
setInterval(() => {
  const snap = snapshot();
  if (!snap) return;
  if (recorder) { const { pulses, ...row } = snap; recorder.rows.push(row); }
  const data = `data: ${JSON.stringify(snap)}\n\n`;
  for (const res of clients) res.write(data);
}, 1000 / 30);

function body(req) {
  return new Promise((resolve) => {
    let d = ''; req.on('data', (c) => (d += c)); req.on('end', () => { try { resolve(JSON.parse(d || '{}')); } catch { resolve({}); } });
  });
}

// ---- recorded runs from the target (results/raw, fetched by tools/target.sh fetch)
const RAW = args.raw ? path.resolve(args.raw) : path.join(RESULTS, 'raw');   // --raw: replay another folder of target runs
function loadRuns() {
  if (!fs.existsSync(RAW)) return [];
  const runs = [];
  for (const f of fs.readdirSync(RAW).filter((x) => /\.json$/.test(x) && !x.includes('.keeld.'))) {
    const id = f.replace(/\.json$/, '');
    let d; try { d = JSON.parse(fs.readFileSync(path.join(RAW, f), 'utf8')); } catch { continue; }
    const run = { id, ...d };
    const mon = path.join(RAW, `${id}.monitor.csv`);
    if (fs.existsSync(mon)) {           // keelprobe ctl: t_s,periods,misses,miss_pct,...
      const rows = fs.readFileSync(mon, 'utf8').trim().split('\n').slice(1).map((l) => l.split(',').map(Number));
      const steady = rows.filter((r) => r[0] > 3);   // after the AI starts
      run.monitorMissPct = steady.length ? mean(steady.map((r) => r[3])) : null;
    }
    const kl = path.join(RAW, `${id}.keeld.jsonl`);
    if (fs.existsSync(kl)) {
      const wins = fs.readFileSync(kl, 'utf8').trim().split('\n').map((l) => { try { return JSON.parse(l); } catch { return null; } }).filter(Boolean);
      const share = (role) => mean(wins.map((w) => w.groups?.find((g) => g.role === role)?.cpu).filter((v) => v != null));
      run.aiCpuMean = share('ai'); run.controlCpuMean = share('control'); run.monitorCpuMean = share('safety');
      run.windows = wins.length;
    }
    runs.push(run);
  }
  return runs.sort((a, b) => a.id.localeCompare(b.id));
}

// ---- one recorded run, aligned on the target's CLOCK_MONOTONIC (plant t0Ns), for side-by-side replay
function readLines(f) { return fs.existsSync(f) ? fs.readFileSync(f, 'utf8').trim().split('\n').filter(Boolean) : []; }
function loadRun(id) {
  const base = path.join(RAW, id);
  if (!fs.existsSync(`${base}.json`)) return null;
  const summary = JSON.parse(fs.readFileSync(`${base}.json`, 'utf8'));
  const t0 = summary.t0Ns ? BigInt(summary.t0Ns) : null;
  const rel = (ns) => (t0 == null ? null : Number(BigInt(ns) - t0) / 1e9);
  // plant trace: t,x,theta,force,disturbance,cmd_gap_ms,acts,ctl_misses,lost (100 Hz) -> 50 Hz
  const trace = readLines(`${base}.csv`).slice(1).map((l) => l.split(',').map(Number)).filter((_, i) => i % 2 === 0)
    .map((r) => [r[0], r[1], r[2], r[3], r[5], r[8], r[6]]);   // t,x,theta,F,gap,lost,acts
  const windows = readLines(`${base}.keeld.jsonl`).map((l) => { try { return JSON.parse(l); } catch { return null; } })
    .filter((w) => w && w.src === 'keeld' && w.groups && w.mono != null)
    .map((w) => ({ t: rel(w.mono), mode: w.mode, host: w.host, selfCpu: w.selfCpu,
      groups: w.groups.map((g) => ({ name: g.name, role: g.role, cpu: g.cpu, threads: g.threads, policy: g.policy,
        budgetUs: g.tids?.[0]?.budgetUs ?? null, contract: g.contract ?? null })),
      contracts: (w.contracts ?? []).map((c) => ({ name: c.name, status: c.status, reason: c.reason })) }));
  const creates = [], work = [];
  for (const l of readLines(`${base}.pool.txt`)) {
    const f = l.split(',');
    if (f[0] === 'create') creates.push({ t: rel(f[1]), n: Number(f[2]), policy: f[3]?.split('=')[1], prio: Number(f[4]?.split('=')[1]) });
    if (f[0] === 'work') work.push({ t: rel(f[1]), threads: Number(f[2]), units: Number(f[3]) });
  }
  // keelprobe ctl: t_s counts seconds from the monitor's own start, ~0.1 s after the plant's t = 0
  const monitor = readLines(`${base}.monitor.csv`).slice(1).map((l) => l.split(',').map(Number)).map((r) => ({ t: r[0], missPct: r[3], worstLateUs: r[4] }));
  // run configuration logged on the target by run-condition.sh (KEY=VALUE lines)
  const config = Object.fromEntries(readLines(`${base}.config.txt`).map((l) => l.match(/^([A-Z_]+)=(.*)$/)).filter(Boolean).map((m) => [m[1], m[2]]));
  return { id, summary, config, aligned: t0 != null, trace, windows, creates, work, monitor };
}

function mean(a) { return a.length ? a.reduce((p, v) => p + v, 0) / a.length : null; }

function saveRecording() {
  if (!recorder) return null;
  fs.mkdirSync(RESULTS, { recursive: true });
  const name = `run-${recorder.condition}-${new Date().toISOString().replace(/[:.]/g, '-')}.json`;
  const rows = recorder.rows;
  const summary = {
    condition: recorder.condition, seed: SEED, seconds: rows.length ? rows.at(-1).t - rows[0].t : 0,
    balanceLost: rows.some((r) => r.lost), lostAtS: rows.find((r) => r.lost)?.lostAt ?? null,
    maxAbsThetaDeg: Math.max(0, ...rows.map((r) => Math.abs(r.th) * 180 / Math.PI)),
    minCmdRate: Math.min(...rows.slice(30).map((r) => r.cmdRate)),
    aiCpuMean: mean(recorder.tel.map((x) => x.groups?.find((g) => g.role === 'ai')?.cpu).filter((v) => v != null)),
  };
  fs.writeFileSync(path.join(RESULTS, name), JSON.stringify({ summary, events, rows, tel: recorder.tel }));
  recorder = null;
  return { name, summary };
}

const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://x');
  if (url.pathname === '/stream') {
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive' });
    clients.add(res); req.on('close', () => clients.delete(res));
    return;
  }
  if (req.method === 'POST' && url.pathname === '/api/reset') { resetSim(); events = [{ t: 0, kind: 'reset' }]; return json(res, { ok: true }); }
  if (req.method === 'POST' && url.pathname === '/api/condition') {
    const b = await body(req); condition = String(b.name ?? 'unlabelled').replace(/[^a-z0-9-]/gi, '').slice(0, 32) || 'unlabelled';
    return json(res, { ok: true, condition });
  }
  if (req.method === 'POST' && url.pathname === '/api/event') {
    const b = await body(req); events.push({ t: sim.t, kind: String(b.kind ?? 'mark').slice(0, 40) }); return json(res, { ok: true });
  }
  if (req.method === 'POST' && url.pathname === '/api/record/start') {
    recorder = { condition, rows: [], tel: [] }; events = [{ t: sim.t, kind: 'record-start' }]; return json(res, { ok: true });
  }
  if (req.method === 'POST' && url.pathname === '/api/record/stop') return json(res, saveRecording() ?? { ok: false });
  if (url.pathname === '/api/events') return json(res, events.slice(-50));
  if (url.pathname === '/api/results') return json(res, loadRuns());
  if (url.pathname === '/api/run') {
    const r = loadRun(String(url.searchParams.get('id') ?? '').replace(/[^A-Za-z0-9_.-]/g, ''));
    if (!r) { res.writeHead(404); return res.end('no such run'); }
    return json(res, r);
  }
  if (url.pathname === '/api/trace') {
    // Downsampled pole angle of one recorded run, straight from the plant's CSV on the target.
    const id = String(url.searchParams.get('run') ?? '').replace(/[^A-Za-z0-9_.-]/g, '');
    const f = path.join(RAW, `${id}.csv`);
    if (!id || !fs.existsSync(f)) { res.writeHead(404); return res.end('no trace'); }
    const rows = fs.readFileSync(f, 'utf8').trim().split('\n').slice(1).map((l) => l.split(',').map(Number));
    const step = Math.max(1, Math.floor(rows.length / 600));
    return json(res, rows.filter((_, i) => i % step === 0).map((r) => [r[0], r[2]]));
  }
  const file = path.join(HERE, 'ui', url.pathname === '/' ? 'index.html' : path.normalize(url.pathname).replace(/^([/\\])+/, ''));
  if (!file.startsWith(path.join(HERE, 'ui')) || !fs.existsSync(file)) { res.writeHead(404); return res.end('not found'); }
  const type = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml' }[path.extname(file)] ?? 'application/octet-stream';
  res.writeHead(200, { 'Content-Type': `${type}; charset=utf-8` }); fs.createReadStream(file).pipe(res);
});
function json(res, o) { res.writeHead(200, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(o)); }
server.listen(HTTP_PORT, () => console.log(REMOTE ? `viewer: http://localhost:${HTTP_PORT}  (plant runs on the QNX target)`
  : `plant: http://localhost:${HTTP_PORT}  state -> ${CTL_HOST}:${CTL_PORT}  seed ${SEED}`));
