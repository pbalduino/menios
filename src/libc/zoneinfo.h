#ifndef MENIOS_ZONEINFO_H
#define MENIOS_ZONEINFO_H
#include <stdbool.h>
#include <time.h>

struct zone_offset { int seconds, daylight; char name[32]; };
bool zone_lookup(time_t epoch,struct zone_offset* result);
void zone_reset(void);
#endif
