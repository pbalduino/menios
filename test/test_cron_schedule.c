#include <assert.h>
#include <string.h>
#include "../app/cron/schedule.h"

int main(void) {
  struct schedule schedule;
  char *command;
  char table[] = "*/15 8-10 31 * 0,7 root /bin/date";
  struct tm now = {.tm_min=15, .tm_hour=9, .tm_mday=2, .tm_mon=2, .tm_wday=0};
  assert(cron_parse(table, true, &schedule, &command) && !strcmp(command,"/bin/date"));
  assert(cron_due(&schedule, &now));
  now.tm_wday = 6;
  assert(!cron_due(&schedule, &now));
  now.tm_mday = 31;
  assert(cron_due(&schedule, &now));
  char denied[] = "@daily guest /bin/date", bad[] = "*/0 * * * * true";
  assert(!cron_parse(denied, true, &schedule, &command));
  assert(!cron_parse(bad, false, &schedule, &command));
  char reboot[] = "@reboot /bin/echo boot";
  assert(cron_parse(reboot, false, &schedule, &command));
  assert(schedule.reboot && !cron_due(&schedule, &now));
  return 0;
}
