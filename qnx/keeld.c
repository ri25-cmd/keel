/*
 * keeld - workload-level CPU contracts for QNX 8.0.
 *
 * QNX 8.0 has no adaptive partitioning. Its sporadic scheduler budgets one
 * thread at a time, so a workload that grows its thread pool multiplies its
 * budget. keeld turns a per-thread mechanism into a per-workload contract:
 *
 *   admit    A contract is accepted only if every reserve at or below it can
 *            still be met under an explicit utilisation bound. Otherwise the
 *            write to /dev/keel fails with ENOSPC and the arithmetic is kept.
 *   enforce  Every 20 ms the threads of each limited workload are enumerated
 *            and the workload's budget is divided across them as per-thread
 *            SCHED_SPORADIC budgets (SchedSet). New threads are absorbed and the
 *            group total stays constant. Only threads whose budget changes are
 *            touched.
 *   observe  Every 250 ms per-process CPU clocks (ClockId) give each workload's
 *            measured share. A starved reserve names the workload that took the
 *            CPU. The same measurement runs in "observe" mode, which enforces
 *            nothing, so all experimental conditions are measured identically.
 *
 * Interface: a resource manager at /dev/keel.
 *   echo "contract name=perception role=ai prio=40 low=5 limit=60% period=10ms" > /dev/keel
 *   echo "contract name=control role=control prio=30 reserve=1ms/5ms" > /dev/keel
 *   echo "attach perception 4110" > /dev/keel
 *   echo "mode keel" > /dev/keel        (or "mode observe")
 *   cat /dev/keel
 *
 * Usage: keeld [-t host:port] [-u 0.90] [-l window-log.jsonl] [-g gid] [-v]
 *   /dev/keel is 0600 root (it changes other processes' scheduling); -g gid makes it 0660.
 */
#include <dirent.h>
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/socket.h>
#include <sys/states.h>
#include <sys/syspage.h>
#include <sys/utsname.h>

#define MAXG 8
#define MAXP 4
#define MAXT 64
#define ENFORCE_NS   20000000ull   /* thread discovery and rebalance period */
#define WINDOW_NS   250000000ull   /* measurement and telemetry window */
#define PRIO_SELF   62

enum kind { K_NONE, K_LIMIT, K_RESERVE };
enum status { S_IDLE, S_OK, S_VIOLATED, S_STARVED };
static const char *status_name[] = { "idle", "ok", "violated", "starved" };

typedef struct {
    pid_t pid; int tid;
    int policy, prio;           /* as last read from the kernel */
    uint64_t budget_ns;         /* budget keeld last applied; 0 = never */
} kthread_t;

typedef struct {
    int used;
    char name[32], role[12];
    enum kind kind;
    int prio, low;
    double limit;               /* K_LIMIT: fraction of the machine at prio */
    uint64_t period_ns;         /* K_LIMIT: replenishment period */
    uint64_t need_ns, need_period_ns;   /* K_RESERVE: CPU per period */
    pid_t pids[MAXP]; int npids;
    kthread_t th[MAXT]; int nth;
    uint64_t cpu_prev[MAXP];
    double share;               /* measured, last window */
    enum status status;
    char why[200];
    uint64_t applies, reapplies;        /* SchedSet calls; re-asserts after drift */
} group_t;

static struct {
    pthread_mutex_t mx;
    group_t g[MAXG];
    int enforce;                /* 1 = keel, 0 = observe */
    double ubound;
    unsigned ncpu;
    char last_reject[400];
    char last_error[200];
    int verbose;
    struct sockaddr_in tel; int tel_fd;
    FILE *log;
    uint64_t self_prev; double self_share;
    char host_json[512];
} K = { .mx = PTHREAD_MUTEX_INITIALIZER, .ubound = 0.90, .host_json = "\"host\":null" };

static uint64_t ts_ns(const struct timespec *t) { return (uint64_t)t->tv_sec * 1000000000ull + (uint64_t)t->tv_nsec; }
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return ts_ns(&t); }
static void ns_ts(uint64_t ns, struct timespec *t) { t->tv_sec = (time_t)(ns / 1000000000ull); t->tv_nsec = (long)(ns % 1000000000ull); }
static void logv(const char *fmt, ...)
{
    if (!K.verbose) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}

static group_t *find_group(const char *name)
{
    for (int i = 0; i < MAXG; i++) if (K.g[i].used && !strcmp(K.g[i].name, name)) return &K.g[i];
    return NULL;
}

/* CPUs a group may hold at or above its priority, as the admission test sees it. */
static double group_cpus(const group_t *g)
{
    if (g->kind == K_LIMIT) return g->limit * K.ncpu;
    if (g->kind == K_RESERVE) return (double)g->need_ns / (double)g->need_period_ns;
    return 0.0;
}

/* ------------------------------------------------------------ admission */
/* For every reserve R: the CPU that can be demanded at or above R's priority
 * (limits and other reserves there, plus R itself) must fit in ubound * ncpu.
 * Work outside any contract is assumed absent above R; the interferer scan
 * reports where that assumption is broken. Fixed-priority scheduling on SMP
 * is not a closed-form guarantee: this is a necessary condition plus a
 * utilisation margin, and the README says so. */
static int admission_ok(const group_t *cand, char *why, size_t n)
{
    const group_t *set[MAXG + 1]; int k = 0;
    for (int i = 0; i < MAXG; i++) if (K.g[i].used && &K.g[i] != cand) set[k++] = &K.g[i];
    set[k++] = cand;
    for (int r = 0; r < k; r++) {
        if (set[r]->kind != K_RESERVE) continue;
        double sum = 0; char terms[200] = "";
        for (int j = 0; j < k; j++) {
            if (set[j]->kind == K_NONE || set[j]->prio < set[r]->prio) continue;
            double c = group_cpus(set[j]);
            sum += c;
            size_t l = strlen(terms);
            snprintf(terms + l, sizeof terms - l, "%s%s %.2f", l ? " + " : "", set[j]->name, c);
        }
        double cap = K.ubound * K.ncpu;
        if (sum > cap + 1e-9) {
            snprintf(why, n, "reserve '%s' at prio %d: %s = %.2f CPU > %.2f x %u CPU",
                     set[r]->name, set[r]->prio, terms, sum, K.ubound, K.ncpu);
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------ parsing */
static uint64_t parse_dur(const char *s)
{
    char *e; double v = strtod(s, &e);
    if (e == s || !(v > 0) || v > 1e6) return 0;    /* negative, NaN or absurd: invalid */
    if (!strncmp(e, "us", 2)) return (uint64_t)(v * 1e3);
    if (!strncmp(e, "ms", 2)) return (uint64_t)(v * 1e6);
    if (!strncmp(e, "s", 1)) return (uint64_t)(v * 1e9);
    return (uint64_t)(v * 1e6);   /* bare number = ms */
}

static void release_threads(group_t *g, pid_t pid);
static void release_group(group_t *g);

/* Returns 0, or an errno for the write() that carried the command. */
static int cmd_contract(char *args)
{
    group_t c; memset(&c, 0, sizeof c);
    c.used = 1; c.prio = -1; c.low = 5; c.period_ns = 10000000ull; strcpy(c.role, "bg");
    for (char *tok = strtok(args, " \t\n"); tok; tok = strtok(NULL, " \t\n")) {
        char *eq = strchr(tok, '=');
        if (!eq) { snprintf(K.last_error, sizeof K.last_error, "bad token '%s'", tok); return EINVAL; }
        *eq = 0; const char *k = tok, *v = eq + 1;
        if (!strcmp(k, "name")) snprintf(c.name, sizeof c.name, "%s", v);
        else if (!strcmp(k, "role")) snprintf(c.role, sizeof c.role, "%s", v);
        else if (!strcmp(k, "prio")) c.prio = atoi(v);
        else if (!strcmp(k, "low")) c.low = atoi(v);
        else if (!strcmp(k, "period")) c.period_ns = parse_dur(v);
        else if (!strcmp(k, "limit")) { c.kind = K_LIMIT; c.limit = atof(v) / 100.0; }
        else if (!strcmp(k, "reserve")) {
            const char *sl = strchr(v, '/');
            if (!sl) { snprintf(K.last_error, sizeof K.last_error, "reserve needs cpu/period, e.g. 1ms/5ms"); return EINVAL; }
            c.kind = K_RESERVE; c.need_ns = parse_dur(v); c.need_period_ns = parse_dur(sl + 1);
        } else { snprintf(K.last_error, sizeof K.last_error, "unknown key '%s'", k); return EINVAL; }
    }
    const char *bad = NULL;
    if (!c.name[0]) bad = "name is required";
    else if (c.prio < 1 || c.prio > 63) bad = "prio must be 1..63";
    else if (c.kind == K_LIMIT && (c.limit <= 0 || c.limit > 1)) bad = "limit must be in (0%, 100%]";
    else if (c.kind == K_LIMIT && (c.low < 1 || c.low >= c.prio)) bad = "low must be >= 1 and below prio";
    else if (c.kind == K_LIMIT && c.period_ns < 2000000ull) bad = "period must be at least 2 ms";
    else if (c.kind == K_RESERVE && (c.need_ns == 0 || c.need_ns >= c.need_period_ns)) bad = "reserve cpu must be less than its period";
    if (bad) { snprintf(K.last_error, sizeof K.last_error, "contract: %s", bad); return EINVAL; }

    group_t *old = find_group(c.name);
    if (old) { c.npids = old->npids; memcpy(c.pids, old->pids, sizeof c.pids); }
    /* A changed contract is tested in place of the one it replaces. */
    char why[300];
    group_t saved;
    if (old) { saved = *old; old->used = 0; }
    int ok = admission_ok(&c, why, sizeof why);
    if (old) *old = saved;
    if (!ok) {
        snprintf(K.last_reject, sizeof K.last_reject, "REJECTED %s: %s", c.name, why);
        fprintf(stderr, "keeld: %s\n", K.last_reject);
        return ENOSPC;
    }
    group_t *slot = old;
    for (int i = 0; !slot && i < MAXG; i++) if (!K.g[i].used) slot = &K.g[i];
    if (!slot) { snprintf(K.last_error, sizeof K.last_error, "too many groups"); return ENOSPC; }
    if (old) {
        /* A new limit re-budgets every thread on the next pass (budget_ns = 0
         * forces it) without an unbudgeted gap. Under any other kind the
         * threads keeld budgeted are released now. */
        if (c.kind != K_LIMIT) release_group(old);
        memcpy(c.th, old->th, sizeof c.th); c.nth = old->nth;
        for (int i = 0; i < c.nth; i++) c.th[i].budget_ns = 0;
        memcpy(c.cpu_prev, old->cpu_prev, sizeof c.cpu_prev);
    }
    *slot = c;
    K.last_reject[0] = 0;
    logv("keeld: admitted %s\n", c.name);
    return EOK;
}

static int cmd_attach(char *args, int detach)
{
    char name[32]; int pid;
    if (sscanf(args, "%31s %d", name, &pid) != 2) { snprintf(K.last_error, sizeof K.last_error, "usage: attach <group> <pid>"); return EINVAL; }
    group_t *g = find_group(name);
    if (!g) { snprintf(K.last_error, sizeof K.last_error, "no contract named '%s'", name); return ENOENT; }
    if (detach) {
        for (int i = 0; i < g->npids; i++) if (g->pids[i] == pid) {
            release_threads(g, pid);
            g->npids--;
            g->pids[i] = g->pids[g->npids]; g->cpu_prev[i] = g->cpu_prev[g->npids];   /* keep pid and its clock paired */
            return EOK;
        }
        return ESRCH;
    }
    if (kill(pid, 0) == -1 && errno == ESRCH) { snprintf(K.last_error, sizeof K.last_error, "pid %d does not exist", pid); return ESRCH; }
    if (g->npids >= MAXP) return ENOSPC;
    for (int i = 0; i < g->npids; i++) if (g->pids[i] == pid) return EOK;
    g->pids[g->npids] = pid; g->cpu_prev[g->npids] = 0; g->npids++;
    return EOK;
}

static int handle_command(char *line)
{
    K.last_error[0] = 0;
    while (*line == ' ' || *line == '\t') line++;
    char *hash = strchr(line, '#'); if (hash) *hash = 0;      /* contract files may carry comments */
    size_t len = strlen(line);
    while (len && (line[len - 1] == ' ' || line[len - 1] == '\t' || line[len - 1] == '\r')) line[--len] = 0;
    if (!*line) return EOK;                                     /* blank or comment-only line */
    if (!strncmp(line, "contract ", 9)) return cmd_contract(line + 9);
    if (!strncmp(line, "attach ", 7)) return cmd_attach(line + 7, 0);
    if (!strncmp(line, "detach ", 7)) return cmd_attach(line + 7, 1);
    if (!strncmp(line, "mode keel", 9)) { K.enforce = 1; return EOK; }
    if (!strncmp(line, "mode observe", 12)) { K.enforce = 0; return EOK; }
    if (!strncmp(line, "drop ", 5)) {
        char name[32]; if (sscanf(line + 5, "%31s", name) != 1) return EINVAL;
        group_t *g = find_group(name); if (!g) return ENOENT; release_group(g); g->used = 0; return EOK;
    }
    snprintf(K.last_error, sizeof K.last_error, "unknown command");
    return EINVAL;
}

/* ------------------------------------------------------------ threads */
/* Refresh the thread list of every pid in g from procfs. Existing entries
 * keep their applied budget; vanished threads are dropped. */
static void refresh_threads(group_t *g)
{
    kthread_t fresh[MAXT]; int n = 0;
    for (int p = 0; p < g->npids; p++) {
        char path[48]; snprintf(path, sizeof path, "/proc/%d/ctl", (int)g->pids[p]);
        int fd = open(path, O_RDONLY);
        if (fd == -1) continue;            /* process exited */
        for (int tid = 1; n < MAXT; ) {
            procfs_status st; memset(&st, 0, sizeof st); st.tid = tid;
            if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) != EOK) break;
            if (st.state != STATE_DEAD) {
                kthread_t t = { g->pids[p], st.tid, st.policy, st.priority, 0 };
                for (int i = 0; i < g->nth; i++)
                    if (g->th[i].pid == t.pid && g->th[i].tid == t.tid) { t.budget_ns = g->th[i].budget_ns; break; }
                fresh[n++] = t;
            }
            tid = st.tid + 1;
        }
        close(fd);
    }
    memcpy(g->th, fresh, sizeof(kthread_t) * (size_t)n);
    g->nth = n;
}

/* Divide the group's budget across its current threads. A thread whose
 * budget is already right, and still SPORADIC, is left alone: re-setting it
 * would restart its replenishment (experiment R7 measures whether it does). */
/* The budget each of nth threads gets under limit group g: the workload's
 * total (limit x CPUs x period) split evenly, capped at 95% of the period
 * (init_budget must stay below repl_period) and floored at 200 us. The floor
 * means that past (total / 200 us) threads the sum exceeds the contract;
 * telemetry shows it. tools/keel-admit.c calls this same function. */
#define BUDGET_FLOOR_NS 200000ull
static uint64_t per_thread_budget_ns(const group_t *g, int nth)
{
    if (g->kind != K_LIMIT || nth <= 0) return 0;
    uint64_t total = (uint64_t)(g->limit * K.ncpu * (double)g->period_ns);
    uint64_t per = total / (uint64_t)nth;
    uint64_t cap = g->period_ns - g->period_ns / 20;
    if (per > cap) per = cap;
    if (per < BUDGET_FLOOR_NS) per = BUDGET_FLOOR_NS;
    return per;
}

static void enforce_group(group_t *g)
{
    if (g->kind != K_LIMIT || g->nth == 0) return;
    uint64_t per = per_thread_budget_ns(g, g->nth);
    for (int i = 0; i < g->nth; i++) {
        kthread_t *t = &g->th[i];
        int drifted = t->budget_ns && t->policy != SCHED_SPORADIC;
        if (t->budget_ns == per && !drifted) continue;
        struct sched_param sp; memset(&sp, 0, sizeof sp);
        sp.sched_priority = g->prio;
        sp.sched_ss_low_priority = g->low;
        sp.sched_ss_max_repl = 8;
        ns_ts(per, &sp.sched_ss_init_budget);
        ns_ts(g->period_ns, &sp.sched_ss_repl_period);
        if (SchedSet(t->pid, t->tid, SCHED_SPORADIC, &sp) == -1) {
            snprintf(g->why, sizeof g->why, "SchedSet(pid %d tid %d): %s", (int)t->pid, t->tid, strerror(errno));
            continue;
        }
        if (drifted) g->reapplies++;
        g->applies++;
        if (K.log) fprintf(K.log, "{\"event\":\"apply\",\"tMonoNs\":%llu,\"group\":\"%s\",\"pid\":%d,\"tid\":%d,\"budgetUs\":%llu,\"drift\":%d}\n",
                           (unsigned long long)mono_ns(), g->name, (int)t->pid, t->tid,
                           (unsigned long long)(per / 1000), drifted);
        t->budget_ns = per; t->policy = SCHED_SPORADIC; t->prio = g->prio;
    }
}

/* Undo enforcement (mode observe, detach, drop, contract change): threads
 * keeld budgeted go back to FIFO at the contract priority. pid 0 = all. */
static void release_threads(group_t *g, pid_t pid)
{
    for (int i = 0; i < g->nth; i++) {
        kthread_t *t = &g->th[i];
        if (!t->budget_ns || (pid && t->pid != pid)) continue;
        struct sched_param sp; memset(&sp, 0, sizeof sp); sp.sched_priority = g->prio;
        SchedSet(t->pid, t->tid, SCHED_FIFO, &sp);
        t->budget_ns = 0;
    }
}
static void release_group(group_t *g) { release_threads(g, 0); }

/* ------------------------------------------------------------ measurement */
static void measure(uint64_t dt_ns)
{
    /* keeld's own cost, from its own process CPU clock. */
    struct timespec self;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &self) == 0) {
        uint64_t now = ts_ns(&self);
        if (K.self_prev) K.self_share = (double)(now - K.self_prev) / ((double)dt_ns * K.ncpu);
        K.self_prev = now;
    }
    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i]; if (!g->used) continue;
        uint64_t used = 0;
        for (int p = 0; p < g->npids; p++) {
            int cid = ClockId(g->pids[p], 0);
            struct timespec ts;
            if (cid == -1 || clock_gettime((clockid_t)cid, &ts) == -1) continue;
            uint64_t now = ts_ns(&ts);
            if (g->cpu_prev[p] && now >= g->cpu_prev[p]) used += now - g->cpu_prev[p];
            g->cpu_prev[p] = now;
        }
        g->share = (double)used / ((double)dt_ns * K.ncpu);
    }
    /* Status. A limit is broken only if it is exceeded while a reserve it
     * outranks is starved: using idle CPU at the low priority is allowed. */
    /* Reset every status first: a reserve below may mark a limit stored in a
     * later slot as violated, and that mark must not be overwritten. */
    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i]; if (!g->used) continue;
        g->why[0] = 0;
        g->status = g->npids ? S_OK : S_IDLE;
    }
    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i]; if (!g->used) continue;
        if (!g->npids || g->kind != K_RESERVE) continue;
        double need = group_cpus(g) / K.ncpu;
        if (g->share >= 0.85 * need) continue;
        g->status = S_STARVED;
        group_t *top = NULL;
        for (int j = 0; j < MAXG; j++) {
            group_t *o = &K.g[j];
            if (!o->used || o == g || o->prio <= g->prio) continue;
            if (!top || o->share > top->share) top = o;
        }
        if (top) {
            snprintf(g->why, sizeof g->why, "got %.1f%% of %.1f%% needed; %s used %.1f%% at prio %d",
                     g->share * 100, need * 100, top->name, top->share * 100, top->prio);
            if (top->kind == K_LIMIT && top->share > top->limit + 0.02) {
                top->status = S_VIOLATED;
                snprintf(top->why, sizeof top->why, "%.1f%% > %.0f%% while '%s' starved%s", top->share * 100,
                         top->limit * 100, g->name, K.enforce ? "" : " (not enforced)");
            }
        } else {
            snprintf(g->why, sizeof g->why, "got %.1f%% of %.1f%% needed; no contracted workload above it",
                     g->share * 100, need * 100);
        }
    }
}

/* ------------------------------------------------------------ telemetry */
static const char *pol_name(int p)
{
    return p == SCHED_FIFO ? "FIFO" : p == SCHED_RR ? "RR" : p == SCHED_SPORADIC ? "SPORADIC" : "OTHER";
}

static size_t render_json(char *b, size_t n)
{
    size_t o = 0;
#define P(...) do { int _w = snprintf(b + o, o < n ? n - o : 0, __VA_ARGS__); if (_w > 0) o += (size_t)_w; } while (0)
    P("{\"src\":\"keeld\",\"mono\":%llu,\"mode\":\"%s\",\"windowMs\":%llu,%s,\"selfCpu\":%.5f,\"groups\":[",
      (unsigned long long)mono_ns(), K.enforce ? "keel" : "observe", (unsigned long long)(WINDOW_NS / 1000000ull), K.host_json, K.self_share);
    int first = 1;
    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i]; if (!g->used) continue;
        P("%s{\"name\":\"%s\",\"role\":\"%s\",\"pid\":%d,\"policy\":\"%s\",\"prio\":%d,\"threads\":%d,\"cpu\":%.4f",
          first ? "" : ",", g->name, g->role, g->npids ? (int)g->pids[0] : -1,
          g->nth ? pol_name(g->th[0].policy) : "-", g->nth ? g->th[0].prio : g->prio, g->nth, g->share);
        if (g->kind == K_LIMIT) P(",\"contract\":{\"share\":%.4f}", g->limit);
        if (g->kind == K_RESERVE) P(",\"contract\":{\"need\":%.4f}", group_cpus(g) / K.ncpu);
        P(",\"applies\":%llu,\"reapplies\":%llu,\"tids\":[", (unsigned long long)g->applies, (unsigned long long)g->reapplies);
        for (int t = 0; t < g->nth && t < 32; t++)
            P("%s{\"tid\":%d,\"policy\":\"%s\",\"prio\":%d,\"budgetUs\":%llu}", t ? "," : "", g->th[t].tid,
              pol_name(g->th[t].policy), g->th[t].prio, (unsigned long long)(g->th[t].budget_ns / 1000));
        P("]}");
        first = 0;
    }
    P("],\"contracts\":[");
    first = 1;
    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i]; if (!g->used || g->kind == K_NONE) continue;
        char terms[120];
        if (g->kind == K_LIMIT)
            snprintf(terms, sizeof terms, "limit %.0f%% at prio %d, %.0f ms window, idle CPU at prio %d%s",
                     g->limit * 100, g->prio, g->period_ns / 1e6, g->low, K.enforce ? "" : " - not enforced");
        else
            snprintf(terms, sizeof terms, "reserve %.1f ms / %.1f ms at prio %d", g->need_ns / 1e6, g->need_period_ns / 1e6, g->prio);
        P("%s{\"name\":\"%s\",\"terms\":\"%s\",\"status\":\"%s\",\"reason\":\"%s\"}", first ? "" : ",", g->name, terms,
          status_name[g->status], g->why);
        first = 0;
    }
    P("],\"rejected\":[");
    if (K.last_reject[0]) P("{\"name\":\"last request\",\"terms\":\"\",\"reason\":\"%s\"}", K.last_reject);
    P("]}");
#undef P
    return o < n ? o : n - 1;
}

static void *enforcer(void *arg)
{
    (void)arg;
    struct sched_param sp; memset(&sp, 0, sizeof sp); sp.sched_priority = PRIO_SELF;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    uint64_t next = mono_ns(), last_win = next;
    int was_enforcing = 0;
    static char json[32768];   /* 8 groups x 32 tids fits */
    for (;;) {
        next += ENFORCE_NS;
        uint64_t t_now = mono_ns();
        if (next < t_now) next = t_now;          /* after a stall, resume the grid; no burst of passes */
        struct timespec ts; ns_ts(next, &ts);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        pthread_mutex_lock(&K.mx);
        for (int i = 0; i < MAXG; i++) {
            group_t *g = &K.g[i]; if (!g->used) continue;
            refresh_threads(g);
            if (K.enforce) enforce_group(g);
            else if (was_enforcing) release_group(g);
        }
        was_enforcing = K.enforce;
        uint64_t now = mono_ns();
        if (now - last_win >= WINDOW_NS) {
            measure(now - last_win);
            last_win = now;
            size_t len = render_json(json, sizeof json);
            if (K.tel_fd >= 0) sendto(K.tel_fd, json, len, 0, (struct sockaddr *)&K.tel, sizeof K.tel);
            if (K.log) { fprintf(K.log, "{\"tMonoNs\":%llu,%s\n", (unsigned long long)now, json + 1); fflush(K.log); }
        }
        pthread_mutex_unlock(&K.mx);
    }
    return NULL;
}

/* ------------------------------------------------------------ /dev/keel */
/* Split written bytes into lines and run each complete line. *ll carries a
 * partial line between calls. Returns EOK or the first command's error. */
#define KEEL_LINE_MAX 511
static int feed_lines(char *line, size_t *ll, const char *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char ch = data[i];
        if (ch == '\n' || ch == '\r') {
            if (*ll) { line[*ll] = 0; *ll = 0; int rc = handle_command(line); if (rc != EOK) return rc; }
            continue;
        }
        if (*ll >= KEEL_LINE_MAX) {
            snprintf(K.last_error, sizeof K.last_error, "line longer than %d bytes", KEEL_LINE_MAX);
            *ll = 0; return E2BIG;
        }
        line[(*ll)++] = ch;
    }
    return EOK;
}

/* tests/test_keeld.c compiles this file on Linux with -DKEEL_UNIT_TEST and
 * stand-in headers: the resource-manager glue and main() are left out there. */
#ifndef KEEL_UNIT_TEST
static size_t render_text(char *b, size_t n)
{
    size_t o = 0;
#define P(...) do { int _w = snprintf(b + o, o < n ? n - o : 0, __VA_ARGS__); if (_w > 0) o += (size_t)_w; } while (0)
    P("keeld  mode=%s  cpus=%u  bound=%.2f\n", K.enforce ? "keel" : "observe", K.ncpu, K.ubound);
    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i]; if (!g->used) continue;
        P("%-12s %-8s prio %2d  threads %2d  cpu %5.1f%%  %-8s %s\n", g->name, g->role, g->prio, g->nth,
          g->share * 100, status_name[g->status], g->why);
        for (int t = 0; t < g->nth; t++)
            P("    pid %d tid %d %s %d budget %llu us\n", (int)g->th[t].pid, g->th[t].tid, pol_name(g->th[t].policy),
              g->th[t].prio, (unsigned long long)(g->th[t].budget_ns / 1000));
    }
    if (K.last_reject[0]) P("%s\n", K.last_reject);
    if (K.last_error[0]) P("error: %s\n", K.last_error);
#undef P
    return o < n ? o : n - 1;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *vocb)
{
    iofunc_ocb_t *ocb = vocb;   /* RESMGR_OCB_T is void: the standard iofunc OCB */
    int st = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (st != EOK) return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    static char text[8192];
    pthread_mutex_lock(&K.mx);
    size_t len = render_text(text, sizeof text);
    pthread_mutex_unlock(&K.mx);
    size_t off = (size_t)ocb->offset, nb = 0;
    if (off < len) { nb = len - off; if (nb > msg->i.nbytes) nb = msg->i.nbytes; }
    _IO_SET_READ_NBYTES(ctp, nb);
    if (!nb) return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, text + off, nb);
    ocb->offset += nb;
    return _RESMGR_NPARTS(1);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *vocb)
{
    iofunc_ocb_t *ocb = vocb;   /* RESMGR_OCB_T is void: the standard iofunc OCB */
    int st = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (st != EOK) return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    size_t nb = _IO_WRITE_GET_NBYTES(msg);
    /* The whole write is read in chunks, so `cat contracts.conf > /dev/keel`
     * applies every line. A line longer than KEEL_LINE_MAX fails the write
     * with E2BIG instead of being cut. Lines before a failing one stay
     * applied; cat /dev/keel shows the error. */
    char chunk[512], line[KEEL_LINE_MAX + 1];
    size_t ll = 0, got = 0;
    int rc = EOK;
    pthread_mutex_lock(&K.mx);
    while (got < nb && rc == EOK) {
        size_t want = nb - got < sizeof chunk ? nb - got : sizeof chunk;
        int r = resmgr_msgget(ctp, chunk, want, sizeof msg->i + got);
        if (r <= 0) { rc = r == -1 ? errno : EIO; break; }
        got += (size_t)r;
        rc = feed_lines(line, &ll, chunk, (size_t)r);
    }
    if (rc == EOK) rc = feed_lines(line, &ll, "\n", 1);   /* a last line without a newline */
    pthread_mutex_unlock(&K.mx);
    if (rc != EOK) return rc;     /* the shell's echo reports it; cat /dev/keel explains it */
    _IO_SET_WRITE_NBYTES(ctp, nb);
    return _RESMGR_NPARTS(0);
}

int main(int argc, char **argv)
{
    const char *tel = "10.0.2.2:7402";
    int opt, gid = -1;
    while ((opt = getopt(argc, argv, "t:u:l:g:v")) != -1) {
        if (opt == 't') tel = optarg;
        else if (opt == 'g') gid = atoi(optarg);
        else if (opt == 'u') K.ubound = atof(optarg);
        else if (opt == 'v') K.verbose = 1;
        else if (opt == 'l') { K.log = fopen(optarg, "w"); if (!K.log) { perror(optarg); return 1; } }
        else { fprintf(stderr, "usage: keeld [-t host:port] [-u bound] [-l log.jsonl] [-g gid] [-v]\n"); return 2; }
    }
    K.ncpu = _syspage_ptr->num_cpu;
    struct utsname u; uname(&u);
    snprintf(K.host_json, sizeof K.host_json, "\"host\":{\"os\":\"%s %s\",\"arch\":\"%s\",\"cpus\":%u}",
             u.sysname, u.release, u.machine, K.ncpu);

    K.tel_fd = socket(AF_INET, SOCK_DGRAM, 0);
    char host[64]; int port = 7402;
    snprintf(host, sizeof host, "%s", tel);
    char *colon = strchr(host, ':'); if (colon) { *colon = 0; port = atoi(colon + 1); }
    K.tel.sin_family = AF_INET; K.tel.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &K.tel.sin_addr) != 1) { fprintf(stderr, "keeld: bad -t\n"); return 2; }

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }
    static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read; iof.write = io_write;
    /* Writing /dev/keel changes other processes' scheduling, so it is root-only
     * (0600). -g <gid> lets one group read and write it too (0660). */
    iofunc_attr_init(&attr, S_IFCHR | (gid >= 0 ? 0660 : 0600), NULL, NULL);
    attr.uid = 0; if (gid >= 0) attr.gid = (gid_t)gid;
    resmgr_attr_t ra; memset(&ra, 0, sizeof ra); ra.nparts_max = 1; ra.msg_max_size = 2048;
    if (resmgr_attach(dpp, &ra, "/dev/keel", _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) { perror("resmgr_attach /dev/keel"); return 1; }

    struct sched_param sp; memset(&sp, 0, sizeof sp); sp.sched_priority = PRIO_SELF;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    pthread_t th; pthread_create(&th, NULL, enforcer, NULL);
    printf("keeld: /dev/keel ready, %u CPUs, utilisation bound %.2f, telemetry -> %s\n", K.ncpu, K.ubound, tel);
    fflush(stdout);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) { perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}
#endif /* KEEL_UNIT_TEST */
