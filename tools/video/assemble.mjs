// Assemble the submission video: title cards (cards.html, rendered to PNG by headless Chrome)
// around the replay rendered from the QNX runs (render.mjs). Every number on the cards is
// taken from results/ (see results/SUMMARY.md); the replay is drawn from results/raw.
//   node tools/video/assemble.mjs [--replay results/video/replay-qnx.mp4] [--out results/video/keel.mp4]
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync, spawnSync } from 'node:child_process';
import { pathToFileURL } from 'node:url';
import puppeteer from 'puppeteer-core';
import ffmpeg from 'ffmpeg-static';

const a = Object.fromEntries(process.argv.slice(2).reduce((acc, v, i, all) => (v.startsWith('--') ? acc.concat([[v.slice(2), all[i + 1]]]) : acc), []));
const HERE = path.dirname(new URL(import.meta.url).pathname.replace(/^\/([A-Z]:)/, '$1'));
const replay = path.resolve(a.replay ?? 'results/video/replay-qnx.mp4');
const out = path.resolve(a.out ?? 'results/video/keel.mp4');
const tmp = path.resolve('build/video'); fs.mkdirSync(tmp, { recursive: true });
// card, seconds (the replay is inserted after card 3)
// 'hook': the decisive seconds of the replay first (2 s to 16.5 s: the pool grows, the left pole falls at 9.7 s)
const plan = [['hook'], [1, 9], [2, 12], [3, 7], ['replay'], [4, 18], [5, 16], [6, 14], [7, 10]];

const chrome = ['C:/Program Files/Google/Chrome/Application/chrome.exe', '/usr/bin/google-chrome'].find((p) => fs.existsSync(p));
const browser = await puppeteer.launch({ executablePath: chrome, headless: true });
const page = await browser.newPage();
await page.setViewport({ width: 1920, height: 1080, deviceScaleFactor: 1 });
// Narration (tools/video/narration/<seg>.wav, from <seg>.txt via tts.ps1): a card lasts as long as its line.
const NARR = path.join(HERE, 'narration');
const dur = (f) => { const m = spawnSync(ffmpeg, ['-i', f]).stderr.toString().match(/Duration: (\d+):(\d+):([\d.]+)/); return m ? m[1] * 3600 + m[2] * 60 + Number(m[3]) : 0; };
const segs = [], audio = [];
const voice = (name, secs) => {
  const wav = path.join(NARR, name + '.wav'), a = path.join(tmp, name + '.m4a');
  const args = fs.existsSync(wav) ? ['-y', '-i', wav, '-af', 'adelay=400|400,apad', '-t', String(secs)] : ['-y', '-f', 'lavfi', '-i', 'anullsrc=r=22050:cl=mono', '-t', String(secs)];
  execFileSync(ffmpeg, [...args, '-ar', '44100', '-ac', '2', '-c:a', 'aac', '-b:a', '160k', a], { stdio: 'ignore' }); audio.push(a);
};
for (let [c, secs] of plan) {
  if (c === 'hook') {
    const hk = path.join(tmp, 'hook.mp4');
    execFileSync(ffmpeg, ['-y', '-ss', '2', '-i', replay, '-t', '14.5', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '16', '-r', '30', hk], { stdio: 'ignore' });
    segs.push(hk); voice('hook', 14.5); continue;
  }
  if (c === 'replay') { segs.push(replay); voice('replay', dur(replay)); continue; }
  const n = path.join(NARR, `c${c}.wav`); if (fs.existsSync(n)) secs = Math.max(secs, Math.ceil(dur(n) + 1.2));
  voice(`c${c}`, secs);
  await page.goto(pathToFileURL(path.join(HERE, 'cards.html')).href + `?c=${c}`);
  const png = path.join(tmp, `card${c}.png`); await page.screenshot({ path: png });
  const mp4 = path.join(tmp, `card${c}.mp4`);
  execFileSync(ffmpeg, ['-y', '-loop', '1', '-i', png, '-t', String(secs), '-r', '30', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '16', '-vf', 'fade=in:0:12', mp4], { stdio: 'ignore' });
  segs.push(mp4);
}
await browser.close();
const list = path.join(tmp, 'list.txt');
fs.writeFileSync(list, segs.map((s) => `file '${s.replace(/\\/g, '/')}'`).join('\n'));
const alist = path.join(tmp, 'alist.txt');
fs.writeFileSync(alist, audio.map((s) => `file '${s.replace(/\\/g, '/')}'`).join('\n'));
execFileSync(ffmpeg, ['-y', '-f', 'concat', '-safe', '0', '-i', list, '-f', 'concat', '-safe', '0', '-i', alist,
  '-map', '0:v', '-map', '1:a', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '18', '-r', '30', '-c:a', 'aac', '-b:a', '160k', '-shortest', '-movflags', '+faststart', out], { stdio: 'ignore' });
console.log(out);
