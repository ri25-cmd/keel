/*
 * keel_plant - the cart-pole "physical world", running on the QNX target.
 *
 * Moving the plant onto the target removes the network stack from the control
 * path. The controller reaches the plant through QNX message passing:
 *   SENSE  MsgSend -> reply carries the current (noisy) state
 *   ACT    MsgSend carries the force; the plant applies it immediately
 * The physics thread runs at priority 63, above everything under test, so the
 * world keeps moving whatever happens to the controller. The host only
 * visualises: telemetry goes out over UDP at 30 Hz and is never used for control.
 *
 * Each run is self-contained and reproducible: fixed seed, fixed duration,
 * fixed initial state. At the end the plant writes a CSV trace and a JSON
 * summary, which are the authoritative results.
 *
 *   keel_plant [-d seconds] [-s seed] [-c condition] [-o dir] [-n run-name] [-t host:port]
 */
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include "keel_plant.h"

#define H          0.0005      /* integration step, s (2 kHz) */
#define TRACK      2.4
#define FORCE_MAX  30.0
#define WATCHDOG   0.050       /* drive releases the force if commands stop */
#define LOST_RAD   0.5
#define TRACE_HZ   100
#define MAXCMD     1024        /* command arrival ring (covers > 2 s at 200 Hz) */

static const double M = 1.0, m = 0.25, L = 0.5, g = 9.81;

/* ---------------------------------------------------------------- rng */
typedef struct { uint32_t a; } rng_t;
static double urand(rng_t *r)
{
    uint32_t t = (r->a += 0x6D2B79F5u);
    t = (t ^ (t >> 15)) * (1u | t);
    t = (t + ((t ^ (t >> 7)) * (61u | t))) ^ t;
    return (double)(t ^ (t >> 14)) / 4294967296.0;
}
static double gauss(rng_t *r) { return sqrt(-2.0 * log(urand(r) + 1e-12)) * cos(2.0 * M_PI * urand(r)); }

/* ---------------------------------------------------------------- physics */
static void deriv(const double s[4], double F, double d[4])
{
    double sn = sin(s[2]), cs = cos(s[2]);
    double tmp = (F + m * L * s[3] * s[3] * sn) / (M + m);
    double thdd = (g * sn - cs * tmp) / (L * (4.0 / 3.0 - m * cs * cs / (M + m)));
    d[0] = s[1]; d[1] = tmp - m * L * thdd * cs / (M + m); d[2] = s[3]; d[3] = thdd;
}
static void rk4(double s[4], double F, double h)
{
    double k1[4], k2[4], k3[4], k4[4], t[4];
    deriv(s, F, k1); for (int i = 0; i < 4; i++) t[i] = s[i] + h / 2 * k1[i];
    deriv(t, F, k2); for (int i = 0; i < 4; i++) t[i] = s[i] + h / 2 * k2[i];
    deriv(t, F, k3); for (int i = 0; i < 4; i++) t[i] = s[i] + h * k3[i];
    deriv(t, F, k4);
    for (int i = 0; i < 4; i++) s[i] += h / 6 * (k1[i] + 2 * k2[i] + 2 * k3[i] + k4[i]);
}

/* ---------------------------------------------------------------- state */
static struct {
    pthread_mutex_t mx;
    double s[4], force, dist, t;
    uint64_t wall0, t0, last_cmd_wall, last_sense_wall;
    int lost; double lost_at;
    rng_t dist_rng, noise_rng;
    uint64_t cmd_ring[MAXCMD]; unsigned cmd_head, cmd_count;
    keel_act_t last;            /* last ACT message, for telemetry */
    double age_ms;              /* sense -> act, last cycle */
    uint64_t acts, senses, host_stalls;
    double max_abs_th; uint64_t max_gap_ns; uint64_t gap_since_ns;
    int done;
} P = { .mx = PTHREAD_MUTEX_INITIALIZER };

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void set_prio(int prio)
{
    struct sched_param sp; memset(&sp, 0, sizeof sp); sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc) fprintf(stderr, "keel_plant: prio %d: %s\n", prio, strerror(rc));
}

static double duration = 40; static uint32_t seed = 7;
static char condition[32] = "unlabelled", outdir[200] = "/tmp/keel/results", runname[120];
static FILE *trace;

/* The physics thread: wake every 1 ms, integrate in 0.5 ms steps up to now. */
static void *physics(void *arg)
{
    (void)arg;
    set_prio(63);
    uint64_t next = mono_ns(), last_trace = 0;
    for (;;) {
        next += 1000000ull;
        struct timespec ts = { (time_t)(next / 1000000000ull), (long)(next % 1000000000ull) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        uint64_t now = mono_ns();
        pthread_mutex_lock(&P.mx);
        double target = (double)(now - P.wall0) / 1e9;
        if (target - P.t > 0.25) {             /* never fast-forward a stalled world */
            P.wall0 = now - (uint64_t)(P.t * 1e9); P.host_stalls++; target = P.t;
        }
        int live = now - P.last_cmd_wall <= (uint64_t)(WATCHDOG * 1e9);
        while (P.t + H <= target) {
            /* Ornstein-Uhlenbeck disturbance, sigma ~1 N, tau 0.2 s: its own RNG stream,
             * indexed only by simulated time, so every condition sees the same forces. */
            P.dist += (-P.dist / 0.2) * H + 1.0 * sqrt(2 * H / 0.2) * gauss(&P.dist_rng);
            rk4(P.s, (live ? P.force : 0.0) + P.dist, H);
            if (P.s[0] > TRACK) { P.s[0] = TRACK; if (P.s[1] > 0) P.s[1] = 0; }
            if (P.s[0] < -TRACK) { P.s[0] = -TRACK; if (P.s[1] < 0) P.s[1] = 0; }
            if (fabs(P.s[2]) >= M_PI / 2) { P.s[2] = copysign(M_PI / 2, P.s[2]); P.s[3] = 0; }
            P.t += H;
            if (!P.lost && fabs(P.s[2]) > LOST_RAD) { P.lost = 1; P.lost_at = P.t; }
            if (fabs(P.s[2]) > P.max_abs_th) P.max_abs_th = fabs(P.s[2]);
        }
        uint64_t lc = P.last_cmd_wall;   /* set by the receive thread: may be newer than now */
        uint64_t gap = (lc && now > lc) ? now - lc : 0;
        if (P.t > 3.0 && gap > P.max_gap_ns) P.max_gap_ns = gap;   /* after warm-up */
        if (trace && now - last_trace >= 1000000000ull / TRACE_HZ) {
            last_trace = now;
            fprintf(trace, "%.4f,%.5f,%.5f,%.4f,%.4f,%.2f,%" PRIu64 ",%" PRIu32 ",%d\n", P.t, P.s[0], P.s[2],
                    live ? P.force : 0.0, P.dist, gap / 1e6, P.acts, P.last.misses, P.lost);
        }
        int finished = P.t >= duration;
        pthread_mutex_unlock(&P.mx);
        if (finished) { P.done = 1; return NULL; }
    }
}

/* ---------------------------------------------------------------- server */
static void *server(void *arg)
{
    name_attach_t *att = arg;
    union { struct _pulse pulse; uint16_t type; keel_sense_t sense; keel_act_t act; } msg;
    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) {                                   /* pulse */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(msg.pulse.scoid);
            continue;
        }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }
        uint64_t now = mono_ns();
        if (msg.type == KEEL_MSG_SENSE) {
            keel_state_t st;
            pthread_mutex_lock(&P.mx);
            static const double noise[4] = { 0.0005, 0.002, 0.001, 0.004 };
            for (int i = 0; i < 4; i++) st.x[i] = P.s[i] + noise[i] * gauss(&P.noise_rng);
            st.t = P.t; P.last_sense_wall = now; P.senses++;
            pthread_mutex_unlock(&P.mx);
            MsgReply(rcvid, EOK, &st, sizeof st);
        } else if (msg.type == KEEL_MSG_ACT) {
            pthread_mutex_lock(&P.mx);
            double u = msg.act.u;
            P.force = u > FORCE_MAX ? FORCE_MAX : u < -FORCE_MAX ? -FORCE_MAX : u;
            P.last_cmd_wall = now; P.last = msg.act; P.acts++;
            P.age_ms = P.last_sense_wall ? (now - P.last_sense_wall) / 1e6 : -1;
            P.cmd_ring[P.cmd_head] = now; P.cmd_head = (P.cmd_head + 1) % MAXCMD;
            if (P.cmd_count < MAXCMD) P.cmd_count++;
            pthread_mutex_unlock(&P.mx);
            MsgReply(rcvid, EOK, NULL, 0);
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- telemetry */
static int tel_fd = -1; static struct sockaddr_in tel_to;

static void *telemetry(void *arg)
{
    (void)arg;
    set_prio(61);        /* above the workloads under test, below keeld and physics */
    static char buf[8192];
    for (;;) {
        usleep(33000);
        uint64_t now = mono_ns();
        pthread_mutex_lock(&P.mx);
        int live = now - P.last_cmd_wall <= (uint64_t)(WATCHDOG * 1e9);
        int rate = 0;
        size_t o = 0;
        char lost_at[24]; snprintf(lost_at, sizeof lost_at, P.lost ? "%.3f" : "null", P.lost_at);
#define W(...) do { int w_ = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (w_ > 0 && (size_t)w_ < sizeof buf - o) o += (size_t)w_; } while (0)
        W("{\"src\":\"keel_plant\",\"t\":%.4f,\"x\":%.5f,\"xd\":%.5f,\"th\":%.5f,\"thd\":%.5f,\"force\":%.3f,\"dist\":%.3f,"
          "\"lost\":%s,\"lostAt\":%s,\"condition\":\"%s\",\"seed\":%u,\"duration\":%.0f,\"pulses\":[",
          P.t, P.s[0], P.s[1], P.s[2], P.s[3], live ? P.force : 0.0, P.dist, P.lost ? "true" : "false",
          lost_at, condition, seed, duration);
        for (unsigned i = 0, first = 1; i < P.cmd_count; i++) {
            uint64_t at = P.cmd_ring[(P.cmd_head + MAXCMD - 1 - i) % MAXCMD];
            double ago = (now - at) / 1e6;
            if (ago > 2000) break;
            if (ago <= 1000) rate++;
            W("%s%.1f", first ? "" : ",", ago); first = 0;
        }
        W("],\"cmdRate\":%d,\"cmdGapMs\":%s%.1f,\"ctl\":{\"cycle\":%" PRIu32 ",\"misses\":%" PRIu32
          ",\"ageMs\":%.3f,\"releaseLateUs\":%.1f,\"cpuUs\":%.1f,\"periodUs\":%" PRIu32 "}}",
          rate, "", P.last_cmd_wall ? (now - P.last_cmd_wall) / 1e6 : -1.0, P.last.cycle, P.last.misses,
          P.age_ms, P.last.release_late_ns / 1e3, P.last.cpu_ns / 1e3, P.last.period_us);
#undef W
        pthread_mutex_unlock(&P.mx);
        if (tel_fd >= 0) sendto(tel_fd, buf, o, 0, (struct sockaddr *)&tel_to, sizeof tel_to);
        if (P.done) return NULL;
    }
}

int main(int argc, char **argv)
{
    const char *tel = NULL;
    int opt;
    while ((opt = getopt(argc, argv, "d:s:c:o:n:t:")) != -1) {
        if (opt == 'd') duration = atof(optarg);
        else if (opt == 's') seed = (uint32_t)strtoul(optarg, NULL, 0);
        else if (opt == 'c') snprintf(condition, sizeof condition, "%s", optarg);
        else if (opt == 'o') snprintf(outdir, sizeof outdir, "%s", optarg);
        else if (opt == 'n') snprintf(runname, sizeof runname, "%s", optarg);   /* file base name, shared with the run's other logs */
        else if (opt == 't') tel = optarg;
        else { fprintf(stderr, "usage: keel_plant [-d s] [-s seed] [-c condition] [-o dir] [-n run-name] [-t host:port]\n"); return 2; }
    }
    P.dist_rng.a = seed; P.noise_rng.a = seed ^ 0x9E3779B9u;
    if (duration <= 0 || duration > 3600) { fprintf(stderr, "keel_plant: -d must be in (0, 3600]\n"); return 2; }
    P.s[2] = 0.03;                                          /* same initial tilt every run */

    if (tel) {
        char host[64]; int port = 7403; snprintf(host, sizeof host, "%s", tel);
        char *c = strchr(host, ':'); if (c) { *c = 0; port = atoi(c + 1); }
        tel_fd = socket(AF_INET, SOCK_DGRAM, 0);   /* -1 if no network stack: telemetry is optional */
        tel_to.sin_family = AF_INET; tel_to.sin_port = htons((uint16_t)port);
        if (inet_pton(AF_INET, host, &tel_to.sin_addr) != 1) { fprintf(stderr, "bad -t\n"); return 2; }
    }
    char stamp[32]; time_t now = time(NULL); strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%S", gmtime(&now));
    char path[300];
    mkdir(outdir, 0755);
    if (!runname[0]) snprintf(runname, sizeof runname, "%s-%s-s%u", condition, stamp, seed);
    snprintf(path, sizeof path, "%s/%s.csv", outdir, runname);
    trace = fopen(path, "w");
    if (!trace) { perror(path); return 1; }   /* the trace is the result: no silent runs */
    if (trace) fprintf(trace, "t,x,theta,force,disturbance,cmd_gap_ms,acts,ctl_misses,lost\n");

    name_attach_t *att = name_attach(NULL, KEEL_PLANT_NAME, 0);
    if (!att) { perror("name_attach " KEEL_PLANT_NAME); return 1; }

    P.wall0 = P.t0 = mono_ns();   /* t0: CLOCK_MONOTONIC at plant t = 0, aligns keeld and pool logs */
    pthread_t th_phys, th_srv, th_tel;
    pthread_create(&th_srv, NULL, server, att);
    pthread_create(&th_tel, NULL, telemetry, NULL);
    pthread_create(&th_phys, NULL, physics, NULL);
    printf("keel_plant: %s, seed %u, %.0f s, trace %s\n", condition, seed, duration, path);
    fflush(stdout);
    pthread_join(th_phys, NULL);
    usleep(100000);

    pthread_mutex_lock(&P.mx);
    if (trace) fclose(trace);
    snprintf(path, sizeof path, "%s/%s.json", outdir, runname);
    FILE *f = fopen(path, "w");
    char summary[600], lost_at[24];
    snprintf(lost_at, sizeof lost_at, P.lost ? "%.3f" : "null", P.lost_at);
    snprintf(summary, sizeof summary,
             "{\"condition\":\"%s\",\"seed\":%u,\"seconds\":%.1f,\"balanceLost\":%s,\"lostAtS\":%s,"
             "\"maxAbsThetaDeg\":%.2f,\"maxCmdGapMs\":%.1f,\"acts\":%" PRIu64 ",\"ctlMisses\":%" PRIu32
             ",\"worldStalls\":%" PRIu64 ",\"t0Ns\":%" PRIu64 "}",
             condition, seed, P.t, P.lost ? "true" : "false", lost_at, P.max_abs_th * 180 / M_PI,
             P.max_gap_ns / 1e6, P.acts, P.last.misses, P.host_stalls, P.t0);
    pthread_mutex_unlock(&P.mx);
    if (f) { fprintf(f, "%s\n", summary); fclose(f); }
    printf("%s\n", summary);
    name_detach(att, 0);
    return 0;
}
