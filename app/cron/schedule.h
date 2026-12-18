#ifndef MENIOS_CRON_SCHEDULE_H
#define MENIOS_CRON_SCHEDULE_H
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

struct schedule {
  uint64_t fields[5];
  bool any_day, any_weekday, reboot;
};
// Parses one mutable row. The returned command borrows storage from the row.
bool cron_parse(char* line,bool system,struct schedule* schedule,char** command);
bool cron_due(const struct schedule* schedule,const struct tm* local);
#endif
