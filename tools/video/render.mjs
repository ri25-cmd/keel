// Render the side-by-side replay (host/ui/compare.html) into an MP4, frame by frame.
// Every frame is drawn from the recorded run files at an exact time, so the video shows
// precisely what the target logged: no screen capture, no dropped frames, no editing of data.
//
//   node tools/video/render.mjs [--url http://localhost:8080/compare.html?ca=native-sporadic]
//        [--from 0] [--to 40] [--speed 1] [--fps 30] [--out results/video/replay.mp4]
//
// Needs the viewer running (node host/plant.mjs --remote) and Chrome installed.
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import puppeteer from 'puppeteer-core';
import ffmpeg from 'ffmpeg-static';

const a = Object.fromEntries(process.argv.slice(2).reduce((acc, v, i, all) => (v.startsWith('--') ? acc.concat([[v.slice(2), all[i + 1]]]) : acc), []));
const url = new URL(a.url ?? 'http://localhost:8080/compare.html');
url.searchParams.set('render', '1');
const fps = Number(a.fps ?? 30), speed = Number(a.speed ?? 1), from = Number(a.from ?? 0);
const out = path.resolve(a.out ?? 'results/video/replay.mp4');
fs.mkdirSync(path.dirname(out), { recursive: true });
const chrome = a.chrome ?? ['C:/Program Files/Google/Chrome/Application/chrome.exe', '/usr/bin/google-chrome', '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'].find((p) => fs.existsSync(p));

const browser = await puppeteer.launch({ executablePath: chrome, headless: true, args: ['--hide-scrollbars', '--force-device-scale-factor=1'] });
const page = await browser.newPage();
await page.setViewport({ width: 1920, height: 1080, deviceScaleFactor: 1 });
await page.goto(url.href, { waitUntil: 'networkidle0' });
await page.waitForFunction('window.keelReady === true', { timeout: 20000 });
await page.evaluate(() => document.fonts.ready);
const end = Math.min(Number(a.to ?? Infinity), await page.evaluate(() => window.keelFrame(0)));
const frames = Math.round((end - from) / speed * fps);

const enc = spawn(ffmpeg, ['-y', '-f', 'image2pipe', '-framerate', String(fps), '-c:v', 'png', '-i', '-',
  '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '16', '-preset', 'slow', '-movflags', '+faststart', out], { stdio: ['pipe', 'ignore', 'inherit'] });
const t0 = Date.now();
for (let f = 0; f <= frames; f++) {
  const t = from + f / fps * speed;
  await page.evaluate((tt) => window.keelFrame(tt), t);
  const png = await page.screenshot({ type: 'png' });
  if (!enc.stdin.write(png)) await new Promise((r) => enc.stdin.once('drain', r));
  if (f % fps === 0) process.stdout.write(`\r${(t).toFixed(1)} s / ${end.toFixed(0)} s  (${((Date.now() - t0) / 1000).toFixed(0)} s elapsed)`);
}
enc.stdin.end();
await new Promise((r) => enc.on('close', r));
await browser.close();
console.log(`\n${out}  ${frames + 1} frames at ${fps} fps, ${speed}x`);
