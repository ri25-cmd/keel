/*
 * keelprobe.c - 30-60 minute feasibility experiment for Keel on QNX 8.0.
 *
 * Question it answers: can an outside process impose a CPU budget on the
 * threads of another, unmodified process - even one running at a HIGHER
 * priority than our control loop - using only QNX 8.0 primitives
 * (procfs thread enumeration, SchedSet(SCHED_SPORADIC), per-process CPU
 * clocks), and does that budget keep holding after the imposing process
 * has exited?
 *
 * Commands (run as root on the QNX target):
 *   keelprobe ctl  <secs> [prio=20] [period_ms=10] [work_ms=2]
 *        Periodic "controller". A monitor thread at priority 63 prints one
 *        line per second: periods, misses, worst lateness, ms since the
 *        last completed period. It keeps reporting even if the loop starves.
 *   keelprobe hog  <nthreads> [prio=40]
 *        Unmodified "rogue AI": spins nthreads at SCHED_FIFO prio, forever.
 *   keelprobe cap  <pid> <budget_us> <period_us> [hi=40] [lo=5]
 *        The governor step: converts every thread of <pid> to SCHED_SPORADIC
 *        and then EXITS. Anything that still holds afterwards is enforced by
 *        the kernel, not by us.
 *   keelprobe uncap <pid> [prio=40]
 *        Put every thread of <pid> back to SCHED_FIFO prio (for A/B runs).
 *   keelprobe pool <start> <max> <every_ms> [prio=40] [budget_us period_us]
 *        Growing AI-style pool; new threads use default (inherited) attrs.
 *        With budget args the creator is SCHED_SPORADIC = native baseline.
 *   keelprobe recap <pid> <budget_us> <period_us> <hz> <secs> [hi=40]
 *        Re-applies the same cap <hz> times a second (replenishment test).
 *   keelprobe share <pid> <secs>
 *        Prints <pid>'s CPU share (percent of all CPUs) once per second.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <inttypes.h>
#include <stdint.h>
#include <pthread.h>
#include <sched.h>
#include <devctl.h>
#include <sys/types.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <sys/procfs.h>

static uint64_t ts_ns(const struct timespec *t)
{
    return (uint64_t)t->tv_sec * 1000000000ull + (uint64_t)t->tv_nsec;
}

static uint64_t mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ts_ns(&t);
}

static void ns_to_ts(uint64_t ns, struct timespec *t)
{
    t->tv_sec = (time_t)(ns / 1000000000ull);
    t->tv_nsec = (long)(ns % 1000000000ull);
}

static int set_self_fifo(int prio)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
    if (rc != EOK) {
        fprintf(stderr, "pthread_setschedparam(FIFO %d): %s\n", prio, strerror(rc));
    }
    return rc;
}

/* Burn exactly `ns` of THIS thread's CPU time (not wall time), so being
 * preempted mid-work makes the period late instead of silently shorter. */
static void burn_cpu_ns(clockid_t self_cpu, uint64_t ns)
{
    struct timespec t;
    clock_gettime(self_cpu, &t);
    uint64_t end = ts_ns(&t) + ns;
    volatile uint64_t x = 0;
    do {
        for (int i = 0; i < 1000; i++) x++;
        clock_gettime(self_cpu, &t);
    } while (ts_ns(&t) < end);
}

/* ---------------------------------------------------------------- ctl */

static volatile uint64_t g_periods, g_misses, g_worst_late_ns, g_last_done_ns;
static volatile int g_running = 1;

struct ctl_cfg { int prio; uint64_t period_ns, work_ns; };

static void *ctl_loop(void *arg)
{
    struct ctl_cfg *c = arg;
    set_self_fifo(c->prio);
    clockid_t self_cpu;
    pthread_getcpuclockid(pthread_self(), &self_cpu);

    uint64_t next = mono_ns();
    while (g_running) {
        next += c->period_ns;
        burn_cpu_ns(self_cpu, c->work_ns);
        uint64_t done = mono_ns();
        g_periods++;
        g_last_done_ns = done;
        if (done > next) {
            g_misses++;
            if (done - next > g_worst_late_ns) g_worst_late_ns = done - next;
            /* Resynchronise so one long stall counts once, not forever. */
            next = done;
        }
        struct timespec ts;
        ns_to_ts(next, &ts);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    }
    return NULL;
}

static int cmd_ctl(int secs, int prio, int period_ms, int work_ms)
{
    struct ctl_cfg c = { prio, (uint64_t)period_ms * 1000000ull, (uint64_t)work_ms * 1000000ull };
    g_last_done_ns = mono_ns();

    /* Monitor at the top of the normal range so it reports during starvation. */
    if (set_self_fifo(63) != EOK) return 1;

    pthread_t th;
    pthread_create(&th, NULL, ctl_loop, &c);

    printf("t_s,periods,misses,miss_pct,worst_late_us,ms_since_last_period\n");
    uint64_t prev_p = 0, prev_m = 0;
    for (int t = 1; t <= secs; t++) {
        sleep(1);
        uint64_t p = g_periods, m = g_misses;
        uint64_t dp = p - prev_p, dm = m - prev_m;
        uint64_t expected = 1000 / (uint64_t)period_ms;
        /* Periods that never ran at all are misses too. */
        uint64_t missed = dm + (dp < expected ? expected - dp : 0);
        printf("%d,%" PRIu64 ",%" PRIu64 ",%.1f,%" PRIu64 ",%" PRIu64 "\n",
               t, dp, missed, 100.0 * (double)missed / (double)expected,
               g_worst_late_ns / 1000, (mono_ns() - g_last_done_ns) / 1000000);
        fflush(stdout);
        g_worst_late_ns = 0;
        prev_p = p;
        prev_m = m;
    }
    g_running = 0;
    return 0;
}

/* ---------------------------------------------------------------- hog */

static void *spinner(void *arg)
{
    (void)arg;
    volatile uint64_t x = 0;
    for (;;) x++;
    return NULL;
}

static int cmd_hog(int n, int prio)
{
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    pthread_attr_setschedparam(&a, &p);

    printf("hog pid %d: %d threads at FIFO %d\n", getpid(), n, prio);
    fflush(stdout);
    pthread_t th[64];
    for (int i = 0; i < n && i < 64; i++) {
        int rc = pthread_create(&th[i], &a, spinner, NULL);
        if (rc != EOK) {
            fprintf(stderr, "pthread_create: %s\n", strerror(rc));
            return 1;
        }
    }
    pthread_join(th[0], NULL);
    return 0;
}

/* ---------------------------------------------------------------- pool */
/* An AI-runtime-like thread pool that GROWS over time. New threads are
 * created with DEFAULT attributes, so they inherit the creating thread's
 * scheduling, as an unmodified runtime would. Optional budget args make the
 * creator SCHED_SPORADIC first: "correctly configured native sporadic". */

static volatile uint64_t g_units[64];

/* A pool worker: pure computation, counting completed units of work. */
static void *pool_worker(void *arg)
{
    int idx = (int)(intptr_t)arg;
    volatile uint64_t x = 0;
    for (;;) {
        for (uint32_t i = 0; i < (1u << 20); i++) x++;
        g_units[idx]++;
    }
    return NULL;
}

static int cmd_pool(int start, int max, int every_ms, int prio, int budget_us, int period_us)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    int policy = SCHED_FIFO;
    if (budget_us > 0 && period_us > 0) {
        policy = SCHED_SPORADIC;
        p.sched_ss_low_priority = 5;
        p.sched_ss_max_repl = 8;
        ns_to_ts((uint64_t)budget_us * 1000ull, &p.sched_ss_init_budget);
        ns_to_ts((uint64_t)period_us * 1000ull, &p.sched_ss_repl_period);
    }
    int rc = pthread_setschedparam(pthread_self(), policy, &p);
    if (rc != EOK) {
        fprintf(stderr, "creator setschedparam: %s\n", strerror(rc));
        return 1;
    }
    printf("pool pid %d policy %s prio %d: %d threads now, +1 every %d ms up to %d\n",
           getpid(), policy == SCHED_SPORADIC ? "SPORADIC" : "FIFO", prio, start, every_ms, max);
    fflush(stdout);
    /* One loop on a 100 ms grid: creates threads on schedule and, once a second,
     * reports useful work done (units of 2^20 iterations, summed over threads).
     * Lines are "t_mono_ns,threads,units_per_s" so they line up with keeld's log. */
    if (max > 64) max = 64;
    pthread_t th;
    int n = 0;
    uint64_t t0 = mono_ns(), next_create = t0, next_report = t0 + 1000000000ull, prev_units = 0;
    for (uint64_t tick = t0;; ) {
        if (n < max && mono_ns() >= next_create) {
            rc = pthread_create(&th, NULL, pool_worker, (void *)(intptr_t)n);   /* default attr: inherit */
            if (rc != EOK) { fprintf(stderr, "pthread_create: %s\n", strerror(rc)); return 1; }
            struct sched_param q; int pol;
            pthread_getschedparam(th, &pol, &q);
            printf("create,%" PRIu64 ",%d,policy=%s,prio=%d\n", mono_ns(), n + 1,
                   pol == SCHED_SPORADIC ? "SPORADIC" : pol == SCHED_FIFO ? "FIFO" : pol == SCHED_RR ? "RR" : "OTHER", q.sched_priority);
            fflush(stdout);
            n++;
            if (n >= start) next_create += (uint64_t)every_ms * 1000000ull;
        }
        if (mono_ns() >= next_report) {
            uint64_t units = 0;
            for (int i = 0; i < n; i++) units += g_units[i];
            printf("work,%" PRIu64 ",%d,%" PRIu64 "\n", mono_ns(), n, units - prev_units);
            fflush(stdout);
            prev_units = units;
            next_report += 1000000000ull;
        }
        tick += 100000000ull;
        struct timespec ts; ns_to_ts(tick, &ts);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    }
    return 0;
}

/* ------------------------------------------------- per-thread walk */

typedef int (*thread_fn)(pid_t pid, int tid, void *ctx);

static int for_each_thread(pid_t pid, thread_fn fn, void *ctx)
{
    char path[64];
    /* QNX 8.0: devctl() goes to /proc/<pid>/ctl (fall back to "as" for 7.x). */
    snprintf(path, sizeof path, "/proc/%d/ctl", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd == -1) {
        snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
        fd = open(path, O_RDONLY);
    }
    if (fd == -1) {
        fprintf(stderr, "open /proc/%d: %s\n", (int)pid, strerror(errno));
        return -1;
    }
    int count = 0, tid = 1;
    for (;;) {
        procfs_status st;
        memset(&st, 0, sizeof st);
        st.tid = tid;
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) != EOK) break;
        if (fn(pid, st.tid, ctx) == 0) count++;
        tid = st.tid + 1;
    }
    close(fd);
    return count;
}

struct cap_ctx { uint64_t budget_ns, period_ns; int hi, lo; };

static int cap_one(pid_t pid, int tid, void *v)
{
    struct cap_ctx *c = v;
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = c->hi;
    p.sched_ss_low_priority = c->lo;
    p.sched_ss_max_repl = 8;
    ns_to_ts(c->budget_ns, &p.sched_ss_init_budget);
    ns_to_ts(c->period_ns, &p.sched_ss_repl_period);
    if (SchedSet(pid, tid, SCHED_SPORADIC, &p) == -1) {
        fprintf(stderr, "  tid %d: SchedSet(SPORADIC) failed: %s\n", tid, strerror(errno));
        return -1;
    }
    struct sched_param q;
    int pol = SchedGet(pid, tid, &q);
    printf("  tid %d -> policy %d (SPORADIC=%d) prio %d low %d\n",
           tid, pol, SCHED_SPORADIC, q.sched_priority, q.sched_ss_low_priority);
    return 0;
}

static int uncap_one(pid_t pid, int tid, void *v)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = *(int *)v;
    if (SchedSet(pid, tid, SCHED_FIFO, &p) == -1) {
        fprintf(stderr, "  tid %d: SchedSet(FIFO) failed: %s\n", tid, strerror(errno));
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------- share */

static int cmd_share(pid_t pid, int secs)
{
    set_self_fifo(63);
    int cid = ClockId(pid, 0);
    if (cid == -1) {
        perror("ClockId");
        return 1;
    }
    unsigned ncpu = _syspage_ptr->num_cpu;
    struct timespec t;
    clock_gettime((clockid_t)cid, &t);
    uint64_t prev = ts_ns(&t), prev_wall = mono_ns();
    printf("t_s,cpu_share_pct_of_%u_cpus\n", ncpu);
    for (int s = 1; s <= secs; s++) {
        sleep(1);
        if (clock_gettime((clockid_t)cid, &t) == -1) {
            perror("clock_gettime");
            return 1;
        }
        uint64_t cur = ts_ns(&t), wall = mono_ns();
        printf("%d,%.1f\n", s, 100.0 * (double)(cur - prev) / ((double)(wall - prev_wall) * ncpu));
        fflush(stdout);
        prev = cur;
        prev_wall = wall;
    }
    return 0;
}

/* ---------------------------------------------------------------- main */

static int arg(int argc, char **argv, int i, int def)
{
    return argc > i ? atoi(argv[i]) : def;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: see header of keelprobe.c\n");
        return 2;
    }
    const char *c = argv[1];
    if (!strcmp(c, "ctl")) {
        return cmd_ctl(arg(argc, argv, 2, 30), arg(argc, argv, 3, 20),
                       arg(argc, argv, 4, 10), arg(argc, argv, 5, 2));
    }
    if (!strcmp(c, "hog")) {
        return cmd_hog(arg(argc, argv, 2, 2), arg(argc, argv, 3, 40));
    }
    if (!strcmp(c, "cap") && argc >= 5) {
        struct cap_ctx x = { (uint64_t)atoi(argv[3]) * 1000ull, (uint64_t)atoi(argv[4]) * 1000ull,
                             arg(argc, argv, 5, 40), arg(argc, argv, 6, 5) };
        int n = for_each_thread(atoi(argv[2]), cap_one, &x);
        printf("capped %d threads; keelprobe now exits - enforcement is the kernel's\n", n);
        return n > 0 ? 0 : 1;
    }
    if (!strcmp(c, "pool") && argc >= 3) {
        return cmd_pool(arg(argc, argv, 2, 2), arg(argc, argv, 3, 8), arg(argc, argv, 4, 5000),
                        arg(argc, argv, 5, 40), arg(argc, argv, 6, 0), arg(argc, argv, 7, 0));
    }
    if (!strcmp(c, "recap") && argc >= 7) {
        /* Re-apply the same cap at <hz> for <secs>: does reconfiguring
         * refill the budget (leak CPU) or disturb replenishment? */
        struct cap_ctx x = { (uint64_t)atoi(argv[3]) * 1000ull, (uint64_t)atoi(argv[4]) * 1000ull,
                             arg(argc, argv, 7, 40), 5 };
        int hz = atoi(argv[5]), secs = atoi(argv[6]);
        set_self_fifo(63);
        uint64_t next = mono_ns(), step = 1000000000ull / (uint64_t)(hz > 0 ? hz : 1);
        freopen("/dev/null", "w", stdout); /* cap_one prints; keep it quiet */
        for (long i = 0; i < (long)hz * secs; i++) {
            for_each_thread(atoi(argv[2]), cap_one, &x);
            next += step;
            struct timespec ts;
            ns_to_ts(next, &ts);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        }
        return 0;
    }
    if (!strcmp(c, "uncap") && argc >= 3) {
        int prio = arg(argc, argv, 3, 40);
        return for_each_thread(atoi(argv[2]), uncap_one, &prio) > 0 ? 0 : 1;
    }
    if (!strcmp(c, "share") && argc >= 4) {
        return cmd_share(atoi(argv[2]), atoi(argv[3]));
    }
    fprintf(stderr, "bad command\n");
    return 2;
}
