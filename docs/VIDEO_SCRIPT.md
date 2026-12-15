# Video script (as narrated in results/video/keel.mp4)

Narration: Windows offline TTS (tools/video/tts.ps1) from tools/video/narration/*.txt. Every number is from results/SUMMARY.md.

## hook
Same QNX 8 machine. Same AI. Same binaries. On the left, the AI's threads multiply, and the robot falls. On the right, KEEL holds it up.

## c1
One chip runs a balance controller, a safety monitor, and an AI model whose thread pool grows from two to eight threads. QNX 8 budgets threads. Not workloads.

## c2
We measured it on QNX 8. A sporadic budget sized correctly for two threads stops protecting anything at the fourth thread. The other task's share drops to zero.

## c3
Same binaries, same seed, same neural network. Left: native per-thread budgets. Right: one KEEL contract for the whole pool.

## replay
Watch the AI threads appear. On the left, every new thread brings its own budget. The pool takes both CPUs, the controller stops getting time, and at nine point seven seconds, the pole falls. On the right, keel-d re-divides one sixty percent contract across however many threads exist. The safety monitor keeps its deadlines, and the pole stays up for the whole run. Every frame is drawn from logs the QNX target wrote.

## c4
The results. Native: the pole fell, and ninety-two percent of monitor deadlines were missed. KEEL, with the controller at top priority, held the pole in three runs out of three: fewer than eight missed deadlines in eight thousand, about one percent monitor misses, and the same AI throughput as native. Priority alone, without the contract, hung the target in both attempts.

## c5
Any QNX developer can use it. Write contracts to slash dev slash keel. Launch an unmodified binary with keel-run. And check a configuration on the host with keel-admit, which refuses contracts that cannot fit, and shows the arithmetic.

## c6
It is native QNX: SchedSet with sporadic scheduling on another process's threads, proc-fs thread discovery, Clock-ID measurement, and a resource manager, built with q-c-c.

## c7
Physical AI will run models whose thread counts change at runtime. KEEL gives QNX a contract per workload: admitted, enforced, and measured. Open source, on GitHub.
