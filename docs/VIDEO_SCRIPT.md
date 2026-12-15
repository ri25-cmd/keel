# KEEL demo video: 2:50 shot list

Hard limit is under 3:00. Every number on screen and in the narration is **the real measured value**
from `results/raw/`, read off the actual recording. Never use a figure from this script.

| Time | Shot (screen) | Narration |
|---|---|---|
| 0:00–0:15 | Workstation, full screen. **native-sporadic** run: the pole is upright, then the AI pool grows (thread count ticks 2→4→6→8), the controller's CPU share collapses, and the pole falls. Freeze on the fall. | "This pole is balanced by a real-time controller on QNX 8.0. Next to it, an AI workload adds threads, exactly as inference runtimes do. Watch what happens to the controller." |
| 0:15–0:40 | Diagram: an AI pool of N threads, each with its own sporadic budget, and the totals summed. Text overlay: "budget × threads". | "QNX 8.0 has no adaptive partitioning. Sporadic scheduling budgets threads, not workloads. A budget sized correctly for two threads becomes four times that at eight. No setting was wrong here. The mechanism budgets the wrong unit." |
| 0:40–1:05 | Terminal on the QNX target: `echo "contract name=perception role=ai prio=40 limit=60% period=10ms" > /dev/keel`. Then an oversized contract, rejected with `ENOSPC`, then `cat /dev/keel`. | "KEEL turns that into a workload contract. A contract is written to /dev/keel, a QNX resource manager. KEEL admits it only if every reserve below it still fits. Ask for too much and the write fails. Neither process is modified." |
| 1:05–1:50 | Same seed, same tilt, same binaries: the **keel** run. Split screen or replay alongside 0:00. The pool grows to 8 threads, the pole holds, and the AI-share trace stays at its contract line. Overlay the measured deltas: deadline misses, max \|θ\|, AI throughput, all **use the real measured value**. | "Same experiment, same seed, now under KEEL. Every 20 milliseconds KEEL finds the new threads and divides the workload's budget across them. The total stays constant. The controller keeps its time, and the AI still gets its contracted share: [real AI share] and [real throughput]." |
| 1:50–2:25 | **Proof** on the QNX terminal: `uname -a`, the `qcc -Vgcc_ntox86_64` build log, `pidin` showing keeld, keel_ctl, keelprobe and their threads, `cat /dev/keel`, then `ls results/raw/` with a raw `.jsonl` scrolled. Overlay a results table across 4 conditions × 5 seeds: **use the real measured value**. | "This is genuine QNX 8.0 on QEMU, built with qcc. Here are the processes, the live contract table and the raw logs. Four arrangements, five seeds each, every number taken from these files and published in the repository." |
| 2:25–2:50 | Workstation with the pole steady, then the README limitations, then the title card: KEEL — Intelligence without interference. | "Physical AI means inference and control on one chip. QNX gives us the primitives. KEEL makes the guarantee hold at the level engineers reason about: the workload. It is measured behaviour, not a certification, and it is open source today." |

## Recording checklist

- [ ] OBS Studio, canvas and output at **1920×1080**, 30 or 60 fps, MP4.
- [ ] Record the real runs. No re-enacted or simulated QNX output.
- [ ] Terminal font ≥ 18 pt. Hide desktop notifications, bookmarks and personal accounts.
- [ ] Narration recorded separately and checked for levels. Captions burned in or uploaded as SRT.
- [ ] **No copyrighted music.** Use silence or self-made audio. Show no third-party trademarks
      beyond QNX naming as required.
- [ ] Check every on-screen number against `results/raw/` before export.
- [ ] Final length **under 3:00**. Upload to YouTube as **Public** and paste the URL into Devpost
      and the README.
