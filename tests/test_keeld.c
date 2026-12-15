/*
 * Unit tests for keeld's logic, run on Linux against stand-in QNX headers
 * (tests/stubs) and a fake kernel below. They test the contract parser,
 * admission arithmetic, budget division, thread absorption, drift
 * re-assertion and status attribution. They say nothing about how QNX's
 * scheduler behaves: that is measured on the target (experiment/EXPERIMENT.md).
 *
 *   make -C tests test
 */
#include <math.h>
#include "../qnx/keeld.c"

/* ------------------------------------------------------------ fake kernel */
#define FK_MAX 128
static struct { int pid, tid, state, policy, prio; uint64_t budget_ns; } fk[FK_MAX];
static int fk_n, fk_schedset_calls;
static uint64_t fk_cpu[100000];            /* per-pid CPU clock, ns */
static struct keel_test_syspage fk_syspage = { 1 };
struct keel_test_syspage *_syspage_ptr = &fk_syspage;

static void fk_reset(void) { fk_n = 0; fk_schedset_calls = 0; memset(fk_cpu, 0, sizeof fk_cpu); }
static void fk_thread(int pid, int tid) { fk[fk_n].pid = pid; fk[fk_n].tid = tid; fk[fk_n].state = STATE_RUNNING; fk[fk_n].policy = SCHED_FIFO; fk[fk_n].prio = 40; fk[fk_n].budget_ns = 0; fk_n++; }
static int fk_find(int pid, int tid) { for (int i = 0; i < fk_n; i++) if (fk[i].pid == pid && fk[i].tid == tid) return i; return -1; }

int keel_test_open(const char *path, int flags)
{
    (void)flags; int pid;
    if (sscanf(path, "/proc/%d/ctl", &pid) != 1) return -1;
    for (int i = 0; i < fk_n; i++) if (fk[i].pid == pid) return 1000 + pid;
    errno = ENOENT; return -1;
}
int keel_test_close(int fd) { (void)fd; return 0; }
int keel_test_kill(int pid, int sig) { (void)sig; for (int i = 0; i < fk_n; i++) if (fk[i].pid == pid) return 0; errno = ESRCH; return -1; }

/* DCMD_PROC_TIDSTATUS returns the first thread whose tid >= the requested one. */
int devctl(int fd, int dcmd, void *data, size_t n, int *info)
{
    (void)n; (void)info;
    if (dcmd != DCMD_PROC_TIDSTATUS) return EINVAL;
    procfs_status *st = data; int pid = fd - 1000, best = -1;
    for (int i = 0; i < fk_n; i++)
        if (fk[i].pid == pid && fk[i].tid >= st->tid && (best < 0 || fk[i].tid < fk[best].tid)) best = i;
    if (best < 0) return ESRCH;
    st->tid = fk[best].tid; st->state = fk[best].state; st->policy = fk[best].policy; st->priority = fk[best].prio;
    return EOK;
}
int SchedSet(pid_t pid, int tid, int policy, const struct keel_test_sched_param *sp)
{
    int i = fk_find(pid, tid); if (i < 0) { errno = ESRCH; return -1; }
    fk_schedset_calls++;
    fk[i].policy = policy; fk[i].prio = sp->sched_priority;
    fk[i].budget_ns = (uint64_t)sp->sched_ss_init_budget.tv_sec * 1000000000ull + (uint64_t)sp->sched_ss_init_budget.tv_nsec;
    return 0;
}
int ClockId(pid_t pid, int tid) { (void)tid; return 0x7000 + pid; }
/* measure() reads ClockId clocks; those come from fk_cpu, the rest from libc. */
int keel_test_clock_gettime(clockid_t c, struct timespec *t)
{
    if ((int)c >= 0x7000) { ns_ts(fk_cpu[(int)c - 0x7000], t); return 0; }
    return (clock_gettime)(c, t);
}

/* ------------------------------------------------------------ harness */
static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define TEST(name) static void name(void)
static void reset(unsigned ncpu)
{
    memset(K.g, 0, sizeof K.g); K.enforce = 0; K.ubound = 0.90; K.ncpu = ncpu;
    K.last_reject[0] = K.last_error[0] = 0; K.log = NULL; K.self_prev = 0;
    fk_reset();
}
static int cmd(const char *s) { char b[512]; snprintf(b, sizeof b, "%s", s); return handle_command(b); }
static uint64_t group_budget_sum(group_t *g) { uint64_t s = 0; for (int i = 0; i < g->nth; i++) s += g->th[i].budget_ns; return s; }

/* ------------------------------------------------------------ tests */
TEST(test_parse_dur)
{
    CHECK(parse_dur("1ms") == 1000000ull, "1ms");
    CHECK(parse_dur("250us") == 250000ull, "250us");
    CHECK(parse_dur("2s") == 2000000000ull, "2s");
    CHECK(parse_dur("5") == 5000000ull, "bare number is ms");
    CHECK(parse_dur("1.5ms") == 1500000ull, "1.5ms");
    CHECK(parse_dur("x") == 0, "garbage is 0");
}

TEST(test_contract_parser)
{
    reset(1);
    CHECK(cmd("contract name=perception role=ai prio=40 low=5 limit=60% period=10ms") == EOK, "valid limit: %s", K.last_error);
    group_t *g = find_group("perception");
    CHECK(g && g->kind == K_LIMIT && g->prio == 40 && g->low == 5 && fabs(g->limit - 0.6) < 1e-9 && g->period_ns == 10000000ull, "limit fields");
    CHECK(g && !strcmp(g->role, "ai"), "role");
    CHECK(cmd("contract name=control role=control prio=30 reserve=1ms/5ms") == EOK, "valid reserve: %s", K.last_error);
    g = find_group("control");
    CHECK(g && g->kind == K_RESERVE && g->need_ns == 1000000ull && g->need_period_ns == 5000000ull, "reserve fields");

    CHECK(cmd("contract name=a prio=40 bogus") == EINVAL, "token without '='");
    CHECK(cmd("contract name=a prio=40 colour=red") == EINVAL, "unknown key");
    CHECK(cmd("contract prio=40 limit=10%") == EINVAL, "name required");
    CHECK(cmd("contract name=a prio=0 limit=10%") == EINVAL, "prio 0");
    CHECK(cmd("contract name=a prio=64 limit=10%") == EINVAL, "prio 64");
    CHECK(cmd("contract name=a prio=40 limit=0%") == EINVAL, "limit 0");
    CHECK(cmd("contract name=a prio=40 limit=101%") == EINVAL, "limit > 100");
    CHECK(cmd("contract name=a prio=40 low=40 limit=10%") == EINVAL, "low must be below prio");
    CHECK(cmd("contract name=a prio=40 limit=10% period=1ms") == EINVAL, "period < 2 ms");
    CHECK(cmd("contract name=a prio=30 reserve=1ms") == EINVAL, "reserve without period");
    CHECK(cmd("contract name=a prio=30 reserve=5ms/5ms") == EINVAL, "reserve cpu == period");
    CHECK(strstr(K.last_error, "reserve") != NULL, "error text kept: %s", K.last_error);
    CHECK(cmd("frobnicate") == EINVAL, "unknown command");
    CHECK(cmd("attach nosuch 1") == ENOENT, "attach to unknown group");
    CHECK(cmd("mode keel") == EOK && K.enforce == 1, "mode keel");
    CHECK(cmd("mode observe") == EOK && K.enforce == 0, "mode observe");
    CHECK(cmd("drop perception") == EOK && !find_group("perception"), "drop");
}

TEST(test_admission)
{
    reset(1);
    /* The run-condition.sh contract set on 1 CPU: 0.2 + 0.1 + 0.6 = 0.9 for 'monitor'. */
    CHECK(cmd("contract name=control role=control prio=30 reserve=1ms/5ms") == EOK, "control");
    CHECK(cmd("contract name=monitor role=safety prio=20 reserve=2ms/20ms") == EOK, "monitor");
    CHECK(cmd("contract name=perception role=ai prio=40 low=5 limit=60% period=10ms") == EOK, "60%% fits exactly at the bound: %s", K.last_reject);
    /* Raising the AI to 80% puts control at 0.8 + 0.2 = 1.0 > 0.9. */
    CHECK(cmd("contract name=perception role=ai prio=40 low=5 limit=80% period=10ms") == ENOSPC, "80%% must be rejected");
    CHECK(strstr(K.last_reject, "REJECTED perception") && strstr(K.last_reject, "control"), "reject names the reserve: %s", K.last_reject);
    group_t *g = find_group("perception");
    CHECK(g && fabs(g->limit - 0.6) < 1e-9, "rejected change leaves the old contract in force");
    /* Lowering it is a replacement tested in place of the old one, not added to it. */
    CHECK(cmd("contract name=perception role=ai prio=40 low=5 limit=50% period=10ms") == EOK, "50%% replaces 60%%");
    CHECK(K.last_reject[0] == 0, "reject cleared after success");
    /* A limit below a reserve's priority does not count against it. */
    reset(1);
    CHECK(cmd("contract name=control prio=50 reserve=1ms/5ms") == EOK, "control at 50");
    CHECK(cmd("contract name=ai prio=40 low=5 limit=100%") == EOK, "100%% AI below the reserve is admitted");
    /* A new reserve that does not fit under existing work is refused. */
    CHECK(cmd("contract name=late prio=10 reserve=1ms/10ms") == ENOSPC, "reserve under 100%% AI rejected");
    /* Bound scales with CPUs. */
    reset(4);
    CHECK(cmd("contract name=control prio=30 reserve=1ms/5ms") == EOK, "control");
    CHECK(cmd("contract name=ai prio=40 low=5 limit=80%") == EOK, "0.8 x 4 + 0.2 = 3.4 <= 3.6");
    CHECK(cmd("contract name=ai prio=40 low=5 limit=90%") == ENOSPC, "0.9 x 4 + 0.2 = 3.8 > 3.6");
}

static group_t *setup_pool(unsigned ncpu, const char *limit, int pid, int nthreads)
{
    reset(ncpu);
    char c[160]; snprintf(c, sizeof c, "contract name=ai role=ai prio=40 low=5 limit=%s period=10ms", limit);
    cmd(c);
    for (int t = 1; t <= nthreads; t++) fk_thread(pid, t);
    char a[64]; snprintf(a, sizeof a, "attach ai %d", pid);
    CHECK(cmd(a) == EOK, "attach: %s", K.last_error);
    K.enforce = 1;
    return find_group("ai");
}

TEST(test_budget_division)
{
    /* 2 CPUs x 60% x 10 ms = 12 ms per period for the whole workload. */
    group_t *g = setup_pool(2, "60%", 500, 2);
    refresh_threads(g); enforce_group(g);
    CHECK(g->nth == 2, "2 threads found");
    CHECK(g->th[0].budget_ns == 6000000ull && g->th[1].budget_ns == 6000000ull, "6 ms each, got %llu", (unsigned long long)g->th[0].budget_ns);
    CHECK(fk[0].policy == SCHED_SPORADIC && fk[0].budget_ns == 6000000ull && fk[0].prio == 40, "kernel saw SPORADIC 6 ms");

    /* The pool grows to 8: the total stays 12 ms. */
    for (int t = 3; t <= 8; t++) fk_thread(500, t);
    refresh_threads(g); enforce_group(g);
    CHECK(g->nth == 8, "8 threads found");
    CHECK(group_budget_sum(g) == 12000000ull, "group total constant at 12 ms, got %llu", (unsigned long long)group_budget_sum(g));
    for (int i = 0; i < fk_n; i++) CHECK(fk[i].budget_ns == 1500000ull, "thread %d at 1.5 ms", fk[i].tid);

    /* A thread exits: the survivors get its share back. */
    fk[7].state = STATE_DEAD;
    refresh_threads(g); enforce_group(g);
    CHECK(g->nth == 7, "dead thread dropped");
    CHECK(g->th[0].budget_ns == 12000000ull / 7, "re-divided over 7");

    /* One thread on one CPU at 100%: budget capped below the period. */
    g = setup_pool(1, "100%", 501, 1);
    refresh_threads(g); enforce_group(g);
    CHECK(g->th[0].budget_ns == 9500000ull, "cap at 95%% of period, got %llu", (unsigned long long)g->th[0].budget_ns);

    /* Floor: 1% of 1 CPU over 8 threads = 12.5 us each, floored to 200 us. */
    g = setup_pool(1, "1%", 502, 8);
    refresh_threads(g); enforce_group(g);
    CHECK(g->th[0].budget_ns == 200000ull, "floored to 200 us");
    CHECK(group_budget_sum(g) > (uint64_t)(0.01 * 10000000), "documented limitation: floor exceeds the contract");
}

TEST(test_only_changed_threads_touched)
{
    group_t *g = setup_pool(1, "60%", 600, 4);
    refresh_threads(g); enforce_group(g);
    CHECK(fk_schedset_calls == 4, "4 initial applies, got %d", fk_schedset_calls);
    CHECK(g->applies == 4, "applies counter");
    fk_schedset_calls = 0;
    for (int i = 0; i < 10; i++) { refresh_threads(g); enforce_group(g); }
    CHECK(fk_schedset_calls == 0, "steady state touches nothing, got %d", fk_schedset_calls);
}

TEST(test_new_thread_absorbed)
{
    group_t *g = setup_pool(1, "60%", 700, 2);
    refresh_threads(g); enforce_group(g);
    fk_schedset_calls = 0;
    fk_thread(700, 3);                             /* inherits FIFO, no budget */
    refresh_threads(g);
    CHECK(g->th[2].budget_ns == 0 && g->th[2].policy == SCHED_FIFO, "new thread seen as unbudgeted FIFO");
    enforce_group(g);
    CHECK(fk_schedset_calls == 3, "all 3 re-divided (6 ms -> 2 ms), got %d", fk_schedset_calls);
    CHECK(fk[2].policy == SCHED_SPORADIC && fk[2].budget_ns == 2000000ull, "new thread capped");
    CHECK(g->reapplies == 0, "a new thread is not drift");
}

TEST(test_drift_reassertion)
{
    group_t *g = setup_pool(1, "60%", 800, 3);
    refresh_threads(g); enforce_group(g);
    fk_schedset_calls = 0;
    fk[1].policy = SCHED_FIFO;                      /* the app resets its own policy */
    refresh_threads(g); enforce_group(g);
    CHECK(fk_schedset_calls == 1, "only the drifted thread is re-set, got %d", fk_schedset_calls);
    CHECK(fk[1].policy == SCHED_SPORADIC, "drift corrected");
    CHECK(g->reapplies == 1, "reapplies counted");
}

TEST(test_observe_and_release)
{
    group_t *g = setup_pool(1, "60%", 900, 2);
    K.enforce = 0;
    refresh_threads(g);
    if (K.enforce) enforce_group(g);
    CHECK(fk_schedset_calls == 0, "observe mode changes nothing");
    K.enforce = 1; enforce_group(g);
    release_group(g);
    CHECK(fk[0].policy == SCHED_FIFO && fk[1].policy == SCHED_FIFO && fk[0].prio == 40, "release restores FIFO at the contract prio");
    CHECK(g->th[0].budget_ns == 0, "release clears applied budget");
}

TEST(test_measure_status)
{
    reset(1);
    cmd("contract name=control role=control prio=30 reserve=1ms/5ms");
    cmd("contract name=ai role=ai prio=40 low=5 limit=60% period=10ms");
    cmd("contract name=spare prio=10 reserve=1ms/10ms");
    fk_thread(10, 1); fk_thread(20, 1);
    cmd("attach control 10"); cmd("attach ai 20");
    group_t *ai = find_group("ai"), *ctl = find_group("control"), *spare = find_group("spare");
    fk_cpu[10] = fk_cpu[20] = 1;                   /* non-zero: first window primes */
    measure(250000000ull);
    /* Window 2: the AI takes 95% of 250 ms, control gets 2% (it needs 20%). */
    fk_cpu[20] += 237500000ull; fk_cpu[10] += 5000000ull;
    measure(250000000ull);
    CHECK(fabs(ai->share - 0.95) < 1e-6, "ai share 95%%, got %f", ai->share);
    CHECK(fabs(ctl->share - 0.02) < 1e-6, "control share 2%%, got %f", ctl->share);
    CHECK(ctl->status == S_STARVED, "control starved");
    CHECK(strstr(ctl->why, "ai used 95.0%") != NULL, "starvation names the AI: %s", ctl->why);
    CHECK(ai->status == S_VIOLATED, "AI over its 60%% limit while a reserve starves");
    CHECK(strstr(ai->why, "(not enforced)") != NULL, "observe mode says so: %s", ai->why);
    CHECK(spare->status == S_IDLE, "no pids = idle");

    /* Window 3: control gets its 20%, the AI may use the rest (idle CPU is allowed). */
    fk_cpu[20] += 200000000ull; fk_cpu[10] += 50000000ull;
    measure(250000000ull);
    CHECK(ctl->status == S_OK && ai->status == S_OK, "no violation when the reserve is met (ai at 80%%)");

    /* 2 CPUs: share is a fraction of the machine. */
    reset(2);
    cmd("contract name=ai prio=40 low=5 limit=50%");
    fk_thread(30, 1); cmd("attach ai 30");
    group_t *g = find_group("ai");
    fk_cpu[30] = 1; measure(100000000ull);
    fk_cpu[30] += 100000000ull; measure(100000000ull);
    CHECK(fabs(g->share - 0.5) < 1e-6, "one busy CPU of two = 50%%, got %f", g->share);
}

TEST(test_render_json)
{
    reset(1);
    cmd("contract name=control role=control prio=30 reserve=1ms/5ms");
    cmd("contract name=ai role=ai prio=40 low=5 limit=60% period=10ms");
    cmd("contract name=ai prio=40 low=5 limit=95%");      /* rejected */
    static char j[16384];
    size_t n = render_json(j, sizeof j);
    int depth = 0, ok = 1;
    for (size_t i = 0; i < n; i++) { if (j[i] == '{' || j[i] == '[') depth++; if (j[i] == '}' || j[i] == ']') depth--; if (depth < 0) ok = 0; }
    CHECK(ok && depth == 0, "balanced JSON: %s", j);
    CHECK(strstr(j, "\"rejected\":[{") != NULL, "rejection reported");
    CHECK(strstr(j, "not enforced") != NULL, "observe mode stated in terms");
    /* Truncation never overruns the buffer. */
    char small[64]; size_t m = render_json(small, sizeof small);
    CHECK(m < sizeof small && small[m] == 0, "truncated safely");
}

TEST(test_per_thread_budget)
{
    reset(4);
    cmd("contract name=ai role=ai prio=40 low=5 limit=60% period=10ms");
    group_t *g = find_group("ai");
    /* 4 CPUs x 60% x 10 ms = 24 ms per period for the workload. */
    CHECK(per_thread_budget_ns(g, 2) == 9500000ull, "2 threads: 12 ms each, capped at 9.5 ms");
    CHECK(per_thread_budget_ns(g, 3) == 8000000ull, "3 threads: 8 ms");
    CHECK(per_thread_budget_ns(g, 8) == 3000000ull, "8 threads: 3 ms");
    CHECK(per_thread_budget_ns(g, 0) == 0, "no threads: 0");
    K.ncpu = 1;
    CHECK(per_thread_budget_ns(g, 100) == BUDGET_FLOOR_NS, "floor at 200 us");
    cmd("contract name=ctl prio=50 reserve=1ms/5ms");
    CHECK(per_thread_budget_ns(find_group("ctl"), 2) == 0, "a reserve has no per-thread budget");
}

TEST(test_parse_dur_invalid)
{
    CHECK(parse_dur("-5ms") == 0, "negative is invalid");
    CHECK(parse_dur("nan") == 0, "NaN is invalid");
    CHECK(cmd("contract name=a prio=30 reserve=-1ms/5ms") == EINVAL, "negative reserve rejected");
}

TEST(test_detach_keeps_clock_paired)
{
    reset(1);
    cmd("contract name=ai role=ai prio=40 low=5 limit=60% period=10ms");
    fk_thread(41, 1); fk_thread(42, 1); fk_thread(43, 1);
    cmd("attach ai 41"); cmd("attach ai 42"); cmd("attach ai 43");
    group_t *g = find_group("ai");
    fk_cpu[41] = 100; fk_cpu[42] = 200; fk_cpu[43] = 300;
    measure(250000000ull);
    CHECK(cmd("detach ai 41") == EOK, "detach");
    CHECK(g->npids == 2 && g->pids[0] == 43 && g->cpu_prev[0] == 300, "moved pid keeps its own clock, got pid %d prev %llu",
          (int)g->pids[0], (unsigned long long)g->cpu_prev[0]);
    fk_cpu[43] += 50000000ull; fk_cpu[42] += 0;
    measure(250000000ull);
    CHECK(fabs(g->share - 0.2) < 1e-6, "share after detach is pid 43's 50 ms / 250 ms, got %f", g->share);
}

TEST(test_detach_drop_release)
{
    group_t *g = setup_pool(1, "60%", 950, 2);
    fk_thread(951, 1);
    cmd("attach ai 951");
    refresh_threads(g); enforce_group(g);
    CHECK(fk[0].policy == SCHED_SPORADIC && fk[2].policy == SCHED_SPORADIC, "both pids budgeted");
    CHECK(cmd("detach ai 951") == EOK, "detach");
    CHECK(fk[2].policy == SCHED_FIFO && fk[0].policy == SCHED_SPORADIC, "detach releases only that pid");
    CHECK(cmd("drop ai") == EOK, "drop");
    CHECK(fk[0].policy == SCHED_FIFO && fk[1].policy == SCHED_FIFO, "drop releases the rest");

    /* limit -> reserve releases; limit -> new limit re-budgets without a gap */
    g = setup_pool(1, "60%", 960, 2);
    refresh_threads(g); enforce_group(g);
    CHECK(cmd("contract name=ai role=ai prio=40 low=5 limit=40% period=10ms") == EOK, "new limit");
    CHECK(fk[0].policy == SCHED_SPORADIC, "still SPORADIC until re-budgeted");
    g = find_group("ai"); enforce_group(g);
    CHECK(fk[0].budget_ns == 2000000ull, "re-budgeted to 40%% / 2, got %llu", (unsigned long long)fk[0].budget_ns);
    CHECK(cmd("contract name=ai role=ai prio=40 reserve=1ms/10ms") == EOK, "limit -> reserve");
    CHECK(fk[0].policy == SCHED_FIFO, "released when no longer a limit");
}

TEST(test_feed_lines)
{
    reset(1);
    char line[KEEL_LINE_MAX + 1]; size_t ll = 0;
    const char *a = "contract name=a role=ai prio=40 low=5 lim", *b = "it=10%\r\ncontract name=b prio=30 reserve=1ms/10ms";
    CHECK(feed_lines(line, &ll, a, strlen(a)) == EOK && !find_group("a"), "partial line waits");
    CHECK(feed_lines(line, &ll, b, strlen(b)) == EOK && find_group("a"), "line split across chunks, CRLF");
    CHECK(!find_group("b"), "unterminated last line waits");
    CHECK(feed_lines(line, &ll, "\n", 1) == EOK && find_group("b"), "flushed at end of write");
    char big[700]; memset(big, 'x', sizeof big);
    ll = 0;
    CHECK(feed_lines(line, &ll, big, sizeof big) == E2BIG, "overlong line is an error, not truncated");
    ll = 0;
    CHECK(feed_lines(line, &ll, "mode keel\nbogus\nmode observe\n", 30) == EINVAL && K.enforce == 1, "stops at first bad line");
}

TEST(test_comments)
{
    reset(2);
    CHECK(cmd("# a comment") == EOK, "comment line accepted");
    CHECK(cmd("   ") == EOK, "blank line accepted");
    CHECK(cmd("contract name=perception role=ai prio=40 limit=60%   # trailing comment") == EOK, "trailing comment stripped");
    CHECK(find_group("perception") && fabs(find_group("perception")->limit - 0.6) < 1e-9, "contract parsed despite comment");
    CHECK(cmd("contract name=x prio=30 reserve=1ms/5ms\r") == EOK, "CRLF line accepted");
}

int main(void)
{
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "parse_dur", test_parse_dur },
        { "comments and blank lines", test_comments },
        { "contract parser", test_contract_parser },
        { "admission", test_admission },
        { "budget division", test_budget_division },
        { "only changed threads touched", test_only_changed_threads_touched },
        { "new thread absorbed", test_new_thread_absorbed },
        { "drift re-assertion", test_drift_reassertion },
        { "observe and release", test_observe_and_release },
        { "measure and attribution", test_measure_status },
        { "telemetry JSON", test_render_json },
        { "per-thread budget", test_per_thread_budget },
        { "parse_dur invalid", test_parse_dur_invalid },
        { "detach keeps clock paired", test_detach_keeps_clock_paired },
        { "detach/drop/replace release", test_detach_drop_release },
        { "write line splitting", test_feed_lines },
    };
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        int before = fails;
        tests[i].fn();
        printf("%-32s %s\n", tests[i].name, fails == before ? "ok" : "FAILED");
    }
    printf("\n%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
