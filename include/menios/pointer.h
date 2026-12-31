#ifndef MENIOS_INCLUDE_POINTER_H
#define MENIOS_INCLUDE_POINTER_H
#include <menios/input.h>
#include <sys/ioctl.h>

/* Per open file description. Counts beyond threshold are multiplied by gain
 * (1..16). Absolute coordinates and wheel deltas are always reported raw. */
typedef struct {
  uint32_t threshold, gain;
} menios_pointer_acceleration_t;
#define MENIOS_POINTER_SET_ACCEL _IOW('m', 1, menios_pointer_acceleration_t)
#endif
