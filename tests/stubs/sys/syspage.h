/* Stand-in for QNX <sys/syspage.h>. Also routes keeld's procfs open/close and
 * kill() to the fake kernel in test_keeld.c (included after the libc headers). */
#pragma once
struct keel_test_syspage { unsigned num_cpu; };
extern struct keel_test_syspage *_syspage_ptr;
int keel_test_open(const char *path, int flags);
int keel_test_close(int fd);
int keel_test_kill(int pid, int sig);
#define open(p, f) keel_test_open(p, f)
#define close(fd) keel_test_close(fd)
#define kill(p, s) keel_test_kill(p, s)
/* Per-process CPU clocks from ClockId() are served by the fake kernel. */
int keel_test_clock_gettime(clockid_t c, struct timespec *t);
#define clock_gettime(c, t) keel_test_clock_gettime(c, t)
