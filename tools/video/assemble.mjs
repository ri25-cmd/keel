// Assemble the submission video: title cards (cards.html, rendered to PNG by headless Chrome)
// around the replay rendered from the QNX runs (render.mjs). Every number on the cards is
// taken from results/ (see results/SUMMARY.md); the replay is drawn from results/raw.
//   node tools/video/assemble.mjs [--replay results/video/replay-qnx.mp4] [--out results/video/keel.mp4]
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { pathToFileURL } from 'node:url';
import puppeteer from 'puppeteer-core';
import ffmpeg from 'ffmpeg-static';

const a = Object.fromEntries(process.argv.slice(2).reduce((acc, v, i, all) => (v.startsWith('--') ? acc.concat([[v.slice(2), all[i + 1]]]) : acc), []));
const HERE = path.dirname(new URL(import.meta.url).pathname.replace(/^\/([A-Z]:)/, '$1'));
const replay = path.resolve(a.replay ?? 'results/video/replay-qnx.mp4');
const out = path.resolve(a.out ?? 'results/video/keel.mp4');
const tmp = path.resolve('build/video'); fs.mkdirSync(tmp, { recursive: true });
// card, seconds (the replay is inserted after card 3)
const plan = [[1, 9], [2, 12], [3, 7], ['replay'], [4, 18], [5, 16], [6, 14], [7, 10]];

const chrome = ['C:/Program Files/Google/Chrome/Application/chrome.exe', '/usr/bin/google-chrome'].find((p) => fs.existsSync(p));
const browser = await puppeteer.launch({ executablePath: chrome, headless: true });
const page = await browser.newPage();
await page.setViewport({ width: 1920, height: 1080, deviceScaleFactor: 1 });
const segs = [];
for (const [c, secs] of plan) {
  if (c === 'replay') { segs.push(replay); continue; }
  await page.goto(pathToFileURL(path.join(HERE, 'cards.html')).href + `?c=${c}`);
  const png = path.join(tmp, `card${c}.png`); await page.screenshot({ path: png });
  const mp4 = path.join(tmp, `card${c}.mp4`);
  execFileSync(ffmpeg, ['-y', '-loop', '1', '-i', png, '-t', String(secs), '-r', '30', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '16', '-vf', 'fade=in:0:12', mp4], { stdio: 'ignore' });
  segs.push(mp4);
}
await browser.close();
const list = path.join(tmp, 'list.txt');
fs.writeFileSync(list, segs.map((s) => `file '${s.replace(/\\/g, '/')}'`).join('\n'));
execFileSync(ffmpeg, ['-y', '-f', 'concat', '-safe', '0', '-i', list, '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '18', '-r', '30', '-movflags', '+faststart', out], { stdio: 'ignore' });
console.log(out);
