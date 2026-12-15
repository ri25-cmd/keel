/* Stand-in for QNX <devctl.h>: unit tests only. */
#pragma once
#include <stddef.h>
#ifndef EOK
#define EOK 0
#endif
int devctl(int fd, int dcmd, void *data, size_t n, int *info);
