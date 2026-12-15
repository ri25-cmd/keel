# Submission checklist: QNX Global Hackathon 2026

Source: the official rules (qnx.devpost.com/rules) and the challenge page, re-read on 15 Dec 2026.
**Deadline: 15 Dec 2026, 2:00 pm EST = 16 Dec, 00:30 IST.** Drafts can be saved on Devpost before then. Nothing can be changed afterwards.

Status key: ✅ done · ⏳ in progress · ❌ not started · 👤 needs the entrant (account or credentials)

## Eligibility and project rules

| Requirement (rules wording, condensed) | How KEEL meets it | Status |
|---|---|---|
| Runs on or targets QNX 8.0 (an application, driver, library or component; QEMU allowed) | keeld, keel_ctl and keel_plant are QNX 8.0 processes, built with qcc and run on QEMU x86_64 | ⏳ awaiting the SDP install |
| Created between 2 Nov and 15 Dec 2026 | All code was written on 14–15 Dec 2026; the git history will show this | ✅ |
| Original work owned by the entrant; open-source components properly licensed | No third-party code is vendored. Built with Claude Code as an assistant; disclosed in the README | ✅ |
| Third-party SDKs/APIs used under their terms | Only QNX SDP 8.0 (QNX Everywhere, non-commercial) and Node.js | ✅ |
| QNX licence terms on publishing performance measurements (flagged in another entry as section 4.6(i)) | Results are reported as **KEEL's own contract outcomes** (deadlines met or missed, budgets held), not as QNX performance figures. 👤 Entrant: please read your QNX Everywhere licence section 4.6 | ⏳ |

## What to submit

| Item | Rules requirement | Plan | Status |
|---|---|---|---|
| Public repo | GitHub, GitLab or Bitbucket; all source, assets, build and run instructions | 👤 Create a GitHub repo `keel` under your account and push | ❌ 👤 |
| Licence | Open-source licence file, detectable in the About section | `LICENSE` (Apache-2.0) at the repo root | ✅ |
| Proof it runs on QNX | The repo must show it genuinely builds for or runs on QNX 8.0, "not merely named in the README" | Commit the raw QNX run output (`results/raw/`), the build log from qcc, and `pidin` / `cat /dev/keel` captures | ❌ |
| Build and run instructions | Must state the **QNX version, target (hardware or QEMU), toolchain** | README "Build and run" section: QNX SDP 8.0, QEMU x86_64 via mkqnximage, `qcc -Vgcc_ntox86_64` | ⏳ (versions filled in after install) |
| Text description | Features and functionality | `docs/DEVPOST.md`, pasted into the form | ❌ |
| Evidence of QNX use | Name the files, functions, output or demo that prove it | "Where QNX is used" table: file, function, QNX API | ⏳ |
| Video | **Under 3:00**; shows the project **functioning on the device it was built for** (the QEMU target); **public on YouTube**; no third-party trademarks or copyrighted music | Screen recording of the real QNX run and the workstation; voice-over or captions; no music, or our own | ❌ 👤 (YouTube upload uses your account) |
| Category | Exactly one | **Robotics & Medical** ("real-time applications where timing, safety or reliability is critical"). Alternative: Developer Tooling. Decide before submitting | ⏳ |
| Codelab (optional bonus) | URL of a tutorial written during the period that teaches a task on QNX 8.0 | `docs/CODELAB.md`: "Give an unmodified thread pool a CPU budget on QNX 8.0" | ❌ |
| English | All materials | ✅ | ✅ |

## Judging: what each criterion asks, and the evidence we will show

Stage One is pass/fail: the project must fit the theme and genuinely use QNX 8.0. Stage Two uses four **equally weighted** criteria. Ties are broken by Technological Implementation first. Judges may score from the video and text alone.

| Criterion (official wording) | Our evidence |
|---|---|
| **Technological Implementation**: well built, effective use of QNX 8.0, real engineering, non-trivial, genuinely runs on QNX | A resource manager (`/dev/keel`), `SchedSet`, `ClockId`, procfs thread discovery, message passing between controller and plant, priority-63 physics. A test suite plus five repeats of each of four conditions, all on QNX |
| **Design**: a complete, coherent product experience, not just a proof of concept | One contract language, one device interface, one workstation, a CLI flow and a codelab |
| **Potential Impact**: a credible, specific case for a real problem in a QNX market, and why a real-time foundation is right | QNX 8.0 has no adaptive partitioning (public forum thread with Aptiv and KPIT; QNX's reply). Physical AI is QNX's own CES theme. Another entry lists "guaranteed AI CPU budget" as future work |
| **Innovation & AI Creativity**: creative, non-obvious use of QNX and genuine understanding of the problem | Turns per-thread sporadic budgets into **per-workload contracts** for unmodified AI thread pools, with a measured comparison against correctly configured native scheduling |

**Bonus targeted: Best Use of QNX-specific Technologies.** The rules name native message passing, resource managers, microkernel architecture, boot customisation, real-time services and security policies. KEEL uses the first, second and fifth directly.
