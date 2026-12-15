/* Stand-in for QNX <sys/neutrino.h>: unit tests only. Replaces POSIX
 * sched_param with the QNX layout that carries the sporadic fields. */
#pragma once
#include <sys/types.h>
#include <pthread.h>
#include <time.h>
#define SCHED_SPORADIC 4
struct keel_test_sched_param {
    int sched_priority, sched_curpriority;
    int sched_ss_low_priority, sched_ss_max_repl;
    struct timespec sched_ss_repl_period, sched_ss_init_budget;
};
#define sched_param keel_test_sched_param
static inline int keel_test_setschedparam(pthread_t t, int p, const struct keel_test_sched_param *s) { (void)t; (void)p; (void)s; return 0; }
#define pthread_setschedparam(t, p, s) keel_test_setschedparam(t, p, s)
int SchedSet(pid_t pid, int tid, int policy, const struct keel_test_sched_param *sp);
int ClockId(pid_t pid, int tid);
