#ifndef MENIOS_SYS_RANDOM_H
#define MENIOS_SYS_RANDOM_H

#include <stddef.h>
#include <sys/types.h>

#define GRND_NONBLOCK 1u

#ifdef __cplusplus
extern "C" {
#endif
ssize_t getrandom(void* buffer, size_t length, unsigned flags);
#ifdef __cplusplus
}
#endif
#endif
