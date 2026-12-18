# Local time and recurring commands

The image builder verifies the bundled IANA 2026f source archive and runs the host's `zic` to install TZif files in `/usr/share/zoneinfo`. Both disk layouts include the database. The default system zone in `/etc/timezone` is UTC. Run `tzselect` to list geographic zones and `tzselect America/Maceio` to persist a selection on a writable root. A process can override it with `TZ`. [IANA database and release history](https://www.iana.org/time-zones)

`date` shows local time and `date -u` shows UTC. Mosh's prompt uses local time. The C library reads TZif transitions and supports POSIX recurring DST rules such as `EST5EDT,M3.2.0,M11.1.0`. The existing meniOS `UTC+03:00` spelling means three hours east of UTC. `mktime` interprets local time, uses `tm_isdst` to disambiguate a repeated hour and normalizes the result. `timegm` interprets UTC. Updates use a new pinned archive and checksum in the image builder; guest HTTPS updates require authenticated TLS.

## Cron on the single-user image

`crontab FILE` checks and installs the current single-user table. Use `crontab -` to read from stdin, `crontab -l` to list it, `crontab -e` to edit it in moe and `crontab -r` to remove it. The utility validates a replacement before renaming it over the previous table. Persistent changes require writable storage.

Init starts one daemon at boot if either crontab exists. If the first table is installed after boot, start the daemon with `crond -n &` in Mosh. Run one scheduler pass and wait for its children with `crond --once`. The daemon reads `/etc/crontab` (with a user field of `root`) and `/var/spool/cron/crontabs/root` (without a user field). Jobs start with a small environment and stdin connected to `/dev/null`. Starts, nonzero wait statuses and invalid rows go to stderr.

```text
# minute hour day-of-month month weekday command
*/15 * * * * /bin/date >> /var/log/clock
@reboot /bin/echo scheduler-started >> /var/log/clock
```

Fields accept decimal values, lists, ranges and steps; both 0 and 7 designate Sunday. When both day fields are restricted, a match on either is enough. The daemon rereads the tables every minute. It logs skipped minutes after a forward clock jump and waits for a new epoch minute after a backward jump. `@reboot` runs on daemon startup. Jobs inherit the single-user identity. Per-user tables, identity switching and enforcement of table ownership require kernel credentials. [Multiuser roadmap](../road/road_to_multiuser.md)
