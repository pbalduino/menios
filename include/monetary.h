#ifndef MENIOS_MONETARY_H
#define MENIOS_MONETARY_H
#include <locale.h>
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
ssize_t strfmon(char *out, size_t size, const char *format, ...);
ssize_t strfmon_l(char *out, size_t size, locale_t loc, const char *format, ...);
#ifdef __cplusplus
}
#endif
#endif
