/*
 * infer.c - a stand-in perception workload that knows nothing about KEEL.
 *
 * It behaves like an inference runtime's worker pool: it starts with <start>
 * threads and adds one every <every_ms> up to <max>, using default
 * (inherited) thread attributes, as a runtime sizing its pool to the machine
 * does. Each thread runs a real 3-layer dense network (float, 256 wide, batch
 * 16) on synthetic frames, so the work is memory- and FPU-bound like an
 * actual model rather than an empty spin loop. Throughput is frames
 * completed: useful work, not CPU burned.
 *
 * It contains no KEEL code and links nothing from KEEL. It is put under a
 * contract from outside:  keel-run perception /tmp/keel/infer 2 8 3000 40
 *
 * Output (same format as keelprobe pool, so the same tooling reads it):
 *   create,<mono_ns>,<n>,policy=<P>,prio=<p>
 *   work,<mono_ns>,<threads>,<frames in the last second>
 *
 *   infer <start> <max> <every_ms> [prio=40] [budget_us period_us]
 * With budget arguments the creating thread is SCHED_SPORADIC (the native
 * per-thread baseline); its threads inherit that policy and budget.
 */
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAXW 32
#define W 256          /* layer width */
#define B 16           /* batch: frames per pass */
#define LAYERS 3

static float g_wt[LAYERS][W][W];
static volatile uint64_t g_frames[MAXW];

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void *worker(void *arg)
{
    int id = (int)(intptr_t)arg;
    static __thread float a[B][W], b[B][W];
    uint32_t seed = 0x9e3779b9u * (uint32_t)(id + 1);
    for (;;) {
        for (int i = 0; i < B; i++)                    /* a fresh synthetic "frame" batch */
            for (int j = 0; j < W; j++) { seed = seed * 1664525u + 1013904223u; a[i][j] = (float)(seed >> 8) / 16777216.0f; }
        float (*in)[W] = a, (*out)[W] = b;
        for (int l = 0; l < LAYERS; l++) {
            for (int i = 0; i < B; i++)
                for (int j = 0; j < W; j++) {
                    float s = 0;
                    for (int k = 0; k < W; k++) s += in[i][k] * g_wt[l][k][j];
                    out[i][j] = s > 0 ? s : 0.01f * s;   /* leaky ReLU */
                }
            float (*t)[W] = in; in = out; out = t;
        }
        g_frames[id] += B;
    }
    return NULL;
}

#ifndef SCHED_SPORADIC
#define SCHED_SPORADIC (-1)   /* Linux smoke builds only; QNX defines it */
#endif
static const char *pol(int p) { return p == SCHED_SPORADIC ? "SPORADIC" : p == SCHED_FIFO ? "FIFO" : p == SCHED_RR ? "RR" : "OTHER"; }

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: infer <start> <max> <every_ms> [prio=40] [budget_us period_us]\n"); return 2; }
    int start = atoi(argv[1]), max = atoi(argv[2]), every_ms = atoi(argv[3]);
    int prio = argc > 4 ? atoi(argv[4]) : 40;
    if (start < 1 || max < start || max > MAXW || every_ms < 1) { fprintf(stderr, "infer: bad arguments\n"); return 2; }
    for (int l = 0; l < LAYERS; l++)                   /* fixed "trained" weights, scaled to keep activations bounded */
        for (int k = 0; k < W; k++)
            for (int j = 0; j < W; j++) g_wt[l][k][j] = (float)(((k * 31 + j * 17 + l * 7) % 97) - 48) / (48.0f * 16.0f);

    struct sched_param sp; memset(&sp, 0, sizeof sp); sp.sched_priority = prio;
    int policy = SCHED_FIFO;
#ifdef __QNXNTO__
    if (argc > 6) {
        long budget_us = atol(argv[5]), period_us = atol(argv[6]);
        policy = SCHED_SPORADIC;
        sp.sched_ss_low_priority = 5;
        sp.sched_ss_max_repl = 8;
        sp.sched_ss_init_budget.tv_sec = budget_us / 1000000; sp.sched_ss_init_budget.tv_nsec = (budget_us % 1000000) * 1000;
        sp.sched_ss_repl_period.tv_sec = period_us / 1000000; sp.sched_ss_repl_period.tv_nsec = (period_us % 1000000) * 1000;
    }
#endif
    int rc = pthread_setschedparam(pthread_self(), policy, &sp);
    if (rc != 0) fprintf(stderr, "infer: %s %d not set (%s); continuing\n", pol(policy), prio, strerror(rc));

    int n = 0;
    uint64_t t0 = mono_ns(), next_create = t0, next_report = t0 + 1000000000ull, prev = 0;
    for (;;) {
        uint64_t now = mono_ns();
        if (n < max && now >= next_create) {
            pthread_t th;
            rc = pthread_create(&th, NULL, worker, (void *)(intptr_t)n);    /* default attributes: inherit */
            if (rc != 0) { fprintf(stderr, "pthread_create: %s\n", strerror(rc)); return 1; }
            struct sched_param q; int p;
            pthread_getschedparam(th, &p, &q);
            printf("create,%" PRIu64 ",%d,policy=%s,prio=%d\n", mono_ns(), n + 1, pol(p), q.sched_priority);
            fflush(stdout);
            n++;
            if (n >= start) next_create += (uint64_t)every_ms * 1000000ull;
        }
        if (now >= next_report) {
            uint64_t f = 0;
            for (int i = 0; i < n; i++) f += g_frames[i];
            printf("work,%" PRIu64 ",%d,%" PRIu64 "\n", mono_ns(), n, f - prev);
            fflush(stdout);
            prev = f;
            next_report += 1000000000ull;
        }
        usleep(20000);
    }
}
