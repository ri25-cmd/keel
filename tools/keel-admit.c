/*
 * keel-admit - check a KEEL contract file on the development host, before it
 * reaches a QNX target.
 *
 * It compiles qnx/keeld.c itself (with -DKEEL_UNIT_TEST and the stand-in QNX
 * headers in tests/stubs), so the parser, the admission test and the budget
 * division below are the exact code keeld runs on QNX, not a re-implementation.
 * Nothing here touches a scheduler: it reports configuration arithmetic only.
 * Whether QNX then delivers those budgets is measured on the target
 * (experiment/EXPERIMENT.md).
 *
 *   keel-admit [-c cpus=2] [-u bound] [-n max_threads] [-s sized_for] <file|->
 *
 * The file holds the same lines you would write to /dev/keel; '#' starts a
 * comment. For each line it prints ADMITTED, REJECTED (with keeld's own
 * arithmetic) or ERROR. Then, for every limit contract, it prints how the
 * workload's CPU ceiling evolves as its thread pool grows, under
 *   native  each thread keeps a fixed SCHED_SPORADIC budget sized for
 *           <sized_for> threads (the correct per-thread configuration for the
 *           pool as it starts), and
 *   keel    keeld re-divides one workload budget across however many threads
 *           exist.
 * Exit status: 0 if every contract was admitted, 1 otherwise (usable in CI).
 *
 * Build: gcc -O2 -DKEEL_UNIT_TEST -Itests/stubs -o keel-admit tools/keel-admit.c -lm -lpthread
 */
#include "../qnx/keeld.c"

/* Stand-ins for the kernel calls keeld.c references. keel-admit never
 * enforces or measures, so none of them is reached. */
static struct keel_test_syspage host_syspage = { 4 };
struct keel_test_syspage *_syspage_ptr = &host_syspage;
int keel_test_open(const char *p, int f) { (void)p; (void)f; errno = ENOENT; return -1; }
int keel_test_close(int fd) { (void)fd; return 0; }
int keel_test_kill(int p, int s) { (void)p; (void)s; errno = ESRCH; return -1; }
int devctl(int fd, int d, void *x, size_t n, int *i) { (void)fd; (void)d; (void)x; (void)n; (void)i; return ENOSYS; }
int SchedSet(pid_t p, int t, int pol, const struct keel_test_sched_param *sp) { (void)p; (void)t; (void)pol; (void)sp; errno = ENOSYS; return -1; }
int ClockId(pid_t p, int t) { (void)p; (void)t; return -1; }
int keel_test_clock_gettime(clockid_t c, struct timespec *t) { return (clock_gettime)(c, t); }

static void usage(void)
{
    fprintf(stderr, "usage: keel-admit [-c cpus=2] [-u bound] [-n max_threads] [-s sized_for] <contracts-file|->\n");
    exit(2);
}

int main(int argc, char **argv)
{
    unsigned cpus = 2; double bound = 0.90; int maxn = 8, sized_for = 2, opt;
    while ((opt = getopt(argc, argv, "c:u:n:s:h")) != -1) {
        if (opt == 'c') cpus = (unsigned)atoi(optarg);
        else if (opt == 'u') bound = atof(optarg);
        else if (opt == 'n') maxn = atoi(optarg);
        else if (opt == 's') sized_for = atoi(optarg);
        else usage();
    }
    if (optind != argc - 1 || cpus < 1 || cpus > 256 || bound <= 0 || bound > 1 || maxn < 1 || maxn > 64 || sized_for < 1) usage();
    FILE *in = strcmp(argv[optind], "-") ? fopen(argv[optind], "r") : stdin;
    if (!in) { perror(argv[optind]); return 2; }

    memset(K.g, 0, sizeof K.g);
    K.ncpu = cpus; K.ubound = bound;
    printf("keel-admit: %u CPUs, utilisation bound %.2f (capacity %.2f CPU)\n"
           "            same parser, admission and budget code as keeld (qnx/keeld.c)\n\n", cpus, bound, bound * cpus);

    char line[512]; int lineno = 0, rejected = 0;
    while (fgets(line, sizeof line, in)) {
        lineno++;
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        char *s = line; while (*s == ' ' || *s == '\t') s++;
        size_t l = strlen(s); while (l && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' ')) s[--l] = 0;
        if (!*s) continue;
        if (strncmp(s, "contract ", 9)) { printf("%3d  SKIPPED   %s  (runtime command, needs a target)\n", lineno, s); continue; }
        char copy[512]; snprintf(copy, sizeof copy, "%s", s);
        int rc = handle_command(copy);
        if (rc == EOK) printf("%3d  ADMITTED  %s\n", lineno, s);
        else if (rc == ENOSPC) { rejected++; printf("%3d  REJECTED  %s\n           %s\n", lineno, s, K.last_reject[0] ? K.last_reject : K.last_error); }
        else { rejected++; printf("%3d  ERROR     %s\n           %s\n", lineno, s, K.last_error); }
    }
    if (in != stdin) fclose(in);

    printf("\nAdmitted contracts, highest priority first. Admission requires, for every reserve,\n"
           "the CPU contracted at or above its priority to fit in %.2f CPU.\n\n", bound * cpus);
    printf("  %-12s %-8s %4s  %-30s %9s\n", "name", "role", "prio", "terms", "CPU");
    for (int p = 63; p >= 1; p--)
        for (int i = 0; i < MAXG; i++) {
            group_t *g = &K.g[i];
            if (!g->used || g->prio != p) continue;
            char terms[64];
            if (g->kind == K_LIMIT) snprintf(terms, sizeof terms, "limit %.0f%% of machine, %llu ms", g->limit * 100, (unsigned long long)(g->period_ns / 1000000));
            else if (g->kind == K_RESERVE) snprintf(terms, sizeof terms, "reserve %.2f ms / %.2f ms", g->need_ns / 1e6, g->need_period_ns / 1e6);
            else snprintf(terms, sizeof terms, "observed only");
            printf("  %-12s %-8s %4d  %-30s %9.2f\n", g->name, g->role, g->prio, terms, group_cpus(g));
        }

    for (int i = 0; i < MAXG; i++) {
        group_t *g = &K.g[i];
        if (!g->used || g->kind != K_LIMIT) continue;
        double contract = g->limit * cpus;
        uint64_t native_per = per_thread_budget_ns(g, sized_for);
        printf("\nWorkload '%s': ceiling as its pool grows (contract %.2f CPU = %.0f%% of %u CPUs, period %llu ms)\n",
               g->name, contract, g->limit * 100, cpus, (unsigned long long)(g->period_ns / 1000000));
        printf("  native: every thread keeps %.2f ms / %llu ms, the correct budget for %d thread%s\n",
               native_per / 1e6, (unsigned long long)(g->period_ns / 1000000), sized_for, sized_for == 1 ? "" : "s");
        printf("  keel:   keeld re-divides the workload budget whenever the thread count changes\n\n");
        printf("  %7s   %14s %12s   %14s %12s\n", "threads", "native/thread", "native CPU", "keel/thread", "keel CPU");
        for (int n = 1; n <= maxn; n++) {
            uint64_t kp = per_thread_budget_ns(g, n);
            /* Each thread can use at most one CPU, and the pool at most all of them. */
            double nat = (double)n * native_per / g->period_ns, kel = (double)n * kp / g->period_ns;
            if (nat > cpus) nat = cpus;
            if (kel > cpus) kel = cpus;
            printf("  %7d   %11.2f ms %9.2f %s   %11.2f ms %9.2f %s\n", n, native_per / 1e6, nat,
                   nat > contract + 1e-9 ? "OVER" : "    ", kp / 1e6, kel, kel > contract + 1e-9 ? "OVER" : "    ");
        }
        printf("\n  OVER = ceiling above the contract. Ceilings are upper bounds from the budgets; the CPU\n"
               "  actually received is measured on the target by keeld (ClockId) and reported in telemetry.\n");
    }
    return rejected ? 1 : 0;
}
