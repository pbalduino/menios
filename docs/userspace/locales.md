# Regional settings

The SDK starts each process in the C locale. Applications call
`setlocale(LC_ALL, "")` to adopt the environment. These Mosh commands select Portuguese and then Spanish.

```sh
export LANG=pt_BR.UTF-8
export TZ=America/Maceio
date +%A,%d/%B/%Y,%H:%M,%Z
export LC_TIME=es_ES.UTF-8
date +%A,%d/%B/%Y,%H:%M,%Z
```

Both commands use the same clock and timezone. The second prints Spanish
weekday and month names. `date -u` selects UTC. With no explicit format,
`date` retains its ISO-style output in C and uses the regional date/time
pattern in the other profiles.

| Profile | Number with grouping | National currency | Regional date |
|---|---|---|---|
| `C`, `POSIX` | 1234.50 | 1234.50 | 12/31/26 |
| `en_US.UTF-8` | 1,234.50 | $1,234.50 | 12/31/2026 |
| `es_ES.UTF-8` | 1.234,50 | 1.234,50 € | 31/12/2026 |
| `pt_BR.UTF-8` | 1.234,50 | R$ 1.234,50 | 31/12/2026 |

The short names `en_US`, `es_ES` and `pt_BR` select the same UTF-8
profiles. The encoding suffix also accepts `.utf8`. `C.UTF-8` selects
the meniOS C profile, which already uses UTF-8.

## Selecting categories

A nonempty `LC_ALL` overrides every category. Otherwise, a category-specific
variable such as `LC_MONETARY` overrides `LANG`. An unset or empty `LANG`
defaults to C. An unknown selection fails and preserves the previous settings.
Calling `setlocale(LC_ALL, NULL)` queries the process-wide selection. Copy the
returned string to save it across calls. The string can be passed back to
`setlocale` even when the six categories differ.

`newlocale` and `duplocale` create independently owned locale objects.
`uselocale` selects one on the calling thread. New threads follow the global
locale. Switch back to `LC_GLOBAL_LOCALE` before releasing an active object
with `freelocale`.

## SDK interfaces

- `localeconv()` exposes independent numeric and monetary conventions.
  For example, `snprintf(buf, sizeof buf, "%'.2f", 1234.5)` produces
  `1.234,50` in Brazilian Portuguese. Compile programs that pass floating-point
  arguments with `MENIOS_ENABLE_SSE=1`.
- `strfmon(buf, sizeof buf, "%n", amount)` formats national currency.
  `%i` uses the international currency code. `strfmon_l` accepts an explicit
  locale. The selected currency supplies its own separators even when
  `LC_NUMERIC=C`.
- `nl_langinfo` and `nl_langinfo_l` expose UTF-8 weekday and month names,
  date/time patterns, currency information, separators and yes/no expressions.
  `strftime` and `strftime_l` use those patterns for `%c`, `%x`, `%X` and `%r`.
  Use `TZ` or `/etc/timezone` to select the zone for `localtime_r`.
- `strcoll` and `strxfrm` use byte order in C. The regional profiles compare
  base letters, accents, then case using Unicode normalization and folding.
  Spanish orders ñ between n and o, including decomposed spellings. These are
  basic regional rules. Filesystem lookup continues to use its own comparison
  policy independently of the process locale.
- `LC_MESSAGES` selects common SDK error translations and message catalogs.
  Other error descriptions retain their English text.

## Catalogs and profile data

`catopen("menios", NL_CAT_LOCALE)` uses `LC_MESSAGES`. A zero flag selects
`LANG`. A slash in the catalog name selects an explicit file. The default
search path is `/usr/share/locale/%L/LC_MESSAGES/%N.cat`. `NLSPATH` can
supply a colon-separated search list using `%N`, `%L`, `%l`, `%t`, `%c`
and `%%`. `catgets` returns the caller's fallback for a missing entry.
A catalog's translations remain available until `catclose`.

The SDK accepts catalogs up to 1 MiB. Catalogs use one UTF-8 entry per line with a positive set number, a positive
message number and text separated by two tab characters. Empty lines and
lines beginning with `#` are ignored. The image builder installs the catalogs
from `config/locales/messages/`. Regional formatting profiles live in
`config/locales/*.json` and compile into the SDK so programs can format text
before opening files.

Run `make test-locale` for category and collation tests. Run
`make build unicode-check-payload` followed by
`python3 scripts/qemu_iso_validation.py --unicode` to test formatting, time,
catalogs and thread-local selections on the guest.
