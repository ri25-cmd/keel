/*
 * keel_ctl - the time-critical balance controller for the KEEL demonstrator.
 *
 * On QNX it reaches keel_plant through message passing (name_open + MsgSend:
 * SENSE, compute, ACT), so no network stack sits in the control path. On
 * Linux, for host-side development only, it falls back to UDP. Every period it
 * takes the newest cart-pole state the plant has streamed to it, spends a
 * fixed amount of its own CPU time on the control computation, and sends
 * back a force. If it is starved of CPU, commands stop or arrive late and
 * the physical simulation on the host responds to exactly that.
 *
 * The CPU work per cycle (--work-us) is real computation that is timed
 * against the thread's own CPU clock. It stands in for the estimation and
 * model-predictive work a production controller does. The README says so.
 *
 * Usage: keel_ctl [--plant 10.0.2.2] [--plant-port 7400] [--port 7401]
 *                 [--period-us 5000] [--work-us 1000] [--prio 30]
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#ifdef __QNXNTO__
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "keel_plant.h"
#endif

#define STATE_MAGIC 0x3154534Bu   /* "KST1" little-endian */
#define CMD_MAGIC   0x314D434Bu   /* "KCM1" */
#define STATE_LEN   48
#define CMD_LEN     48
#define FORCE_MAX   30.0

/* LQR gains from tools/lqr.py (u = -K x, 200 Hz, x = [x, xd, th, thd]). */
static const double K[4] = { -10.667886, -13.403700, -89.635605, -21.829674 };

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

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

static void put_u32(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }
static void put_u64(uint8_t *b, uint64_t v) { memcpy(b, &v, 8); }
static void put_f64(uint8_t *b, double v)   { memcpy(b, &v, 8); }
static uint32_t get_u32(const uint8_t *b)   { uint32_t v; memcpy(&v, b, 4); return v; }
static double get_f64(const uint8_t *b)     { double v; memcpy(&v, b, 8); return v; }

/* The control computation. A real controller would spend this time on state
 * estimation and prediction; here it is a numerical loop whose result feeds
 * the output, so the compiler cannot remove it, timed by our CPU clock. */
static double control_work(clockid_t self_cpu, uint64_t work_ns, double seed)
{
    struct timespec t;
    clock_gettime(self_cpu, &t);
    uint64_t end = ts_ns(&t) + work_ns;
    double acc = seed;
    do {
        for (int i = 0; i < 500; i++) acc = acc * 0.999999 + 1e-9;
        clock_gettime(self_cpu, &t);
    } while (ts_ns(&t) < end);
    return acc;
}

int main(int argc, char **argv)
{
    const char *plant = "10.0.2.2";
    int plant_port = 7400, port = 7401, prio = 30;
    long period_us = 5000, work_us = 1000;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--plant")) plant = argv[i + 1];
        else if (!strcmp(argv[i], "--plant-port")) plant_port = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--port")) port = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--period-us")) period_us = atol(argv[i + 1]);
        else if (!strcmp(argv[i], "--work-us")) work_us = atol(argv[i + 1]);
        else if (!strcmp(argv[i], "--prio")) prio = atoi(argv[i + 1]);
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) fprintf(stderr, "keel_ctl: SCHED_FIFO %d not set (%s); continuing\n", prio, strerror(rc));

#ifndef __QNXNTO__
    /* UDP only for host-side development; on QNX the plant is reached by
     * MsgSend and the network stack is neither needed nor touched. */
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct sockaddr_in me = { 0 }, dst = { 0 };
    me.sin_family = AF_INET;
    me.sin_port = htons((uint16_t)port);
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&me, sizeof me) < 0) { perror("bind"); return 1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)plant_port);
    if (inet_pton(AF_INET, plant, &dst.sin_addr) != 1) { fprintf(stderr, "bad --plant\n"); return 2; }
#else
    (void)plant_port; (void)port;
#endif

#ifdef __QNXNTO__
    int coid = -1;
    for (int tries = 0; coid == -1 && tries < 100 && !g_stop; tries++) {
        coid = name_open(KEEL_PLANT_NAME, 0);
        if (coid == -1) usleep(50000);
    }
    if (coid == -1) { perror("name_open " KEEL_PLANT_NAME); return 1; }
#endif
    clockid_t self_cpu;
    pthread_getcpuclockid(pthread_self(), &self_cpu);

    const uint64_t period = (uint64_t)period_us * 1000ull;
    uint64_t release = mono_ns(), cycle = 0, misses = 0;
    uint32_t state_seq = 0;
    double x[4] = { 0, 0, 0, 0 }, acc = 1.0;
    int have_state = 0;

    printf("keel_ctl: pid %d prio %d period %ld us work %ld us -> %s:%d\n",
           (int)getpid(), prio, period_us, work_us, plant, plant_port);
    fflush(stdout);

    while (!g_stop) {
        uint64_t woke = mono_ns();
        uint64_t release_late = woke > release ? woke - release : 0;

#ifdef __QNXNTO__
        keel_sense_t sense = { KEEL_MSG_SENSE, 0 };
        keel_state_t st;
        if (MsgSend(coid, &sense, sizeof sense, &st, sizeof st) == -1) { perror("MsgSend sense"); break; }
        memcpy(x, st.x, sizeof x); have_state = 1;
#else
        /* Newest state wins; older datagrams are stale by definition. */
        uint8_t buf[256];
        ssize_t n;
        while ((n = recv(fd, buf, sizeof buf, 0)) >= STATE_LEN) {
            if (get_u32(buf) != STATE_MAGIC) continue;
            state_seq = get_u32(buf + 4);
            for (int i = 0; i < 4; i++) x[i] = get_f64(buf + 16 + 8 * i);
            have_state = 1;
        }
#endif

        struct timespec c0;
        clock_gettime(self_cpu, &c0);
        acc = control_work(self_cpu, (uint64_t)work_us * 1000ull, acc);
        double u = 0.0;
        if (have_state) {
            for (int i = 0; i < 4; i++) u -= K[i] * x[i];
            u += (acc - acc); /* acc is consumed; keeps the work observable */
            if (u > FORCE_MAX) u = FORCE_MAX;
            if (u < -FORCE_MAX) u = -FORCE_MAX;
        }
        struct timespec c1;
        clock_gettime(self_cpu, &c1);

        uint64_t done = mono_ns();
        uint64_t deadline = release + period;
        cycle++;
        if (done > deadline) {
            /* Late completion, plus every whole period we slept through. */
            misses += 1 + (done - deadline) / period;
        }

#ifdef __QNXNTO__
        keel_act_t act = { KEEL_MSG_ACT, 0, (uint32_t)cycle, (uint32_t)misses, (uint32_t)period_us, u,
                           release_late, ts_ns(&c1) - ts_ns(&c0) };
        if (MsgSend(coid, &act, sizeof act, NULL, 0) == -1) { perror("MsgSend act"); break; }
        (void)state_seq;
#else
        uint8_t out[CMD_LEN];
        memset(out, 0, sizeof out);
        put_u32(out, CMD_MAGIC);
        put_u32(out + 4, state_seq);
        put_u32(out + 8, (uint32_t)cycle);
        put_u32(out + 12, (uint32_t)misses);
        put_f64(out + 16, u);
        put_u64(out + 24, release_late);
        put_u64(out + 32, ts_ns(&c1) - ts_ns(&c0));
        put_u32(out + 40, (uint32_t)period_us);
        put_u32(out + 44, (uint32_t)(have_state ? 1 : 0));
        sendto(fd, out, sizeof out, 0, (struct sockaddr *)&dst, sizeof dst);
#endif

        /* Next release on the fixed grid; if we overran, skip missed slots
         * rather than bursting to catch up. */
        release += period;
        uint64_t now = mono_ns();
        if (now > release) release += ((now - release) / period + 1) * period;
        struct timespec ts = { (time_t)(release / 1000000000ull), (long)(release % 1000000000ull) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    }
    printf("keel_ctl: %" PRIu64 " cycles, %" PRIu64 " misses\n", cycle, misses);
    return 0;
}
