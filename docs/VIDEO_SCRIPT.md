# KEEL demo video: 2:50 shot list

Hard limit is under 3:00. Every number on screen and in the narration is **the real measured value**
from `results/raw/`, read off the actual recording. Never use a figure from this script. If a result
differs from the expectation written here, the video shows the result.

| Time | Shot (screen) | Narration |
|---|---|---|
| 0:00–0:20 | **`compare.html`, full screen, 1×.** A: native-sporadic. B: keel. Same seed. Both poles upright. The AI pool grows 2→8 threads; in A the per-thread budget bars stay full and the pool ceiling passes the contract line; in B the bars shrink and the ceiling holds. If A falls in the recording, let it fall; freeze on the frame. | "Two identical robots, same code, same seed. Each runs a 200 Hz balance controller on QNX 8.0, and next to it an AI workload that keeps adding threads, the way inference runtimes do. Watch the budget bars." |
| 0:20–0:45 | Stay on compare.html, scrub back to where the third thread is created. Zoom on A's budget bars and ceiling readout. | "On the left is correctly configured native QNX: sporadic scheduling, sized for two threads. But QNX 8.0 budgets threads, not workloads, and it has no adaptive partitioning. Every new thread brings its own budget. Nothing was misconfigured. The mechanism budgets the wrong unit." |
| 0:45–1:05 | **`compare.html?ca=control-first&cb=keel`.** Control-first: the pole holds, the safety monitor's deadline-miss readout climbs. | "The textbook fix is priority. Put the controller first and the pole does hold. But the safety monitor sits below the AI, and it's the one that starves. Priority protects one task. A robot has more than one deadline." |
| 1:05–1:35 | QNX terminal: `sed "s/#.*//" robot.conf > /dev/keel`; `keel-run perception ./infer 2 8 3000 40 &`; then an over-asking `mapping` contract fails with `No space left on device`; `cat /dev/keel` shows the table and the REJECTED arithmetic. Cut to the host: `tools/keel-admit -c 2 examples/overcommit.conf`, same refusal. | "KEEL makes it a workload contract. Contracts are lines written to /dev/keel, a QNX resource manager. keel-run starts any program under contract, unmodified. Ask for more than fits and the write fails, with the arithmetic. The same check runs on your laptop, compiled from the same source, so it can gate CI." |
| 1:35–2:05 | Back to compare.html, B side. Overlay the measured deltas between A, control-first and B: monitor misses, max controller gap, AI CPU share vs 60%, AI useful work. **Use the real measured values.** | "Every 20 ms KEEL finds new threads and re-divides one budget across them with SchedSet. Every 250 ms it measures what each workload really got, with per-process CPU clocks. Result: [real monitor misses], [real AI share], and the AI still does [real throughput] of useful work." |
| 2:05–2:35 | **Proof.** QNX terminal: `uname -a`; `results/build.log` from `qcc -Vgcc_ntox86_64`; `pidin` showing keeld, keel_ctl, keel_plant, infer threads; `cat /dev/keel`; `ls results/raw/` and one raw `.keeld.jsonl` scrolling. Overlay the results table (4 conditions × seeds). **Real values only.** | "This is QNX 8.0 on QEMU with two virtual CPUs, built with qcc. These are the processes, the live contract table and the raw logs. Every number you saw comes from these files, which are in the repository." |
| 2:35–2:50 | README limitations section, then title card: KEEL — Intelligence without interference. | "Physical AI puts inference and control on one chip. QNX gives us the primitives; KEEL makes the budget hold at the level engineers reason about: the workload. It's measured behaviour, not a certification, and it's open source today." |

## Recording checklist

- [ ] OBS Studio, canvas and output at **1920×1080**, 30 or 60 fps, MP4. Browser in full-screen (F11).
- [ ] Replays come from real runs in `results/raw/`. compare.html shows an orange **UI TEST FIXTURE** banner for
      synthetic data: if that banner is visible, do not record.
- [ ] No re-enacted or simulated QNX output. Terminal shots are live on the target.
- [ ] Terminal font ≥ 18 pt. Hide notifications, bookmarks and personal accounts.
- [ ] Narration recorded separately and level-checked. Captions burned in or uploaded as SRT.
- [ ] **No copyrighted music.** Silence or self-made audio. No third-party trademarks beyond required QNX naming.
- [ ] Check every on-screen number against `results/raw/` before export.
- [ ] Final length **under 3:00**. Upload to YouTube as **Public**; paste the URL into Devpost and the README.
