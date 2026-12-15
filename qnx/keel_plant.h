/* Message protocol between keel_ctl and keel_plant (QNX message passing). */
#ifndef KEEL_PLANT_H
#define KEEL_PLANT_H
#include <stdint.h>
#include <sys/iomsg.h>

#define KEEL_PLANT_NAME "keel-plant"
#define KEEL_MSG_SENSE (_IO_MAX + 1)
#define KEEL_MSG_ACT   (_IO_MAX + 2)

typedef struct { uint16_t type, pad; } keel_sense_t;
typedef struct { double x[4]; double t; } keel_state_t;          /* reply to SENSE */
typedef struct {
    uint16_t type, pad;
    uint32_t cycle, misses, period_us;
    double u;
    uint64_t release_late_ns, cpu_ns;
} keel_act_t;
#endif
