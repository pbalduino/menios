#ifndef MENIOS_TLS_CLIENT_H
#define MENIOS_TLS_CLIENT_H

#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct menios_tls menios_tls;

/* Supply independently verified UTC once per boot and at least every 24 hours. */
int menios_tls_set_time(time_t utc);
/* Apply a management-host sample supplied at QEMU launch. */
int menios_tls_set_boot_time(void);

/* Borrow a connected TCP descriptor through free(). Each call has its own
 * timeout in milliseconds. A failed handshake leaves *out NULL. */
int menios_tls_open(int fd, const char *hostname, int timeout_ms, menios_tls **out);
ssize_t menios_tls_read(menios_tls *client, void *buf, size_t len);
ssize_t menios_tls_write(menios_tls *client, const void *buf, size_t len);
int menios_tls_shutdown(menios_tls *client);
void menios_tls_free(menios_tls *client);

#ifdef __cplusplus
}
#endif
#endif
