#ifndef MENIOS_LWIP_CC_H
#define MENIOS_LWIP_CC_H
#include <stdint.h>
#include <string.h>
#define SSIZE_MAX __LONG_MAX__
#define BYTE_ORDER LITTLE_ENDIAN
#define LWIP_PLATFORM_DIAG(x) ((void)0)
void net_tcp_assert(const char* message, const char* file, unsigned line);
#define LWIP_PLATFORM_ASSERT(x) net_tcp_assert(x, __FILE__, __LINE__)
uint32_t net_tcp_random(void);
#define LWIP_RAND() net_tcp_random()
#endif
