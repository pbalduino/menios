#ifndef MENIOS_TLS_PLATFORM_H
#define MENIOS_TLS_PLATFORM_H
#include <stddef.h>
int mbedtls_hardware_poll(void *ctx, unsigned char *out, size_t len, size_t *written);
#endif
