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

enum { MENIOS_POINTER_PS2 = 1, MENIOS_POINTER_USB };
enum { MENIOS_POINTER_MOTION, MENIOS_POINTER_ADDED, MENIOS_POINTER_REMOVED, MENIOS_POINTER_RESYNC };

typedef struct {
  uint32_t id, transport;
  int32_t min_x, max_x, min_y, max_y;
  char name[100];
} menios_pointer_device_t;

typedef struct {
  menios_pointer_event_t event;
  uint32_t id, kind;
} menios_pointer_record_t;

/* NEXT returns the connected device with the smallest ID greater than the
 * supplied ID, or ENOENT. Start at zero. IDs last for one attachment. */
#define MENIOS_POINTER_NEXT _IOWR('m', 2, menios_pointer_device_t)
/* Switch this open description to source-tagged records from this instant.
 * On overrun the first record is RESYNC: enumerate the live devices again. */
#define MENIOS_POINTER_SUBSCRIBE _IO('m', 3)
#endif
