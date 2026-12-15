/* Stand-in for QNX <sys/procfs.h>: only the fields keeld reads. */
#pragma once
#define DCMD_PROC_TIDSTATUS 0x4b31
typedef struct { int tid, state, policy, priority; } procfs_status;
