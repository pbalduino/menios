#ifndef MENIOS_INCLUDE_MENIOS_RESOLVER_H
#define MENIOS_INCLUDE_MENIOS_RESOLVER_H
#include <netinet/in.h>
#ifdef __cplusplus
extern "C" {
#endif
// Per-process override, at most three IPv4 recursive servers. Network byte order;
// port zero selects DNS port 53. A zero count restores NET_DNS_GET configuration.
// Returns 0 or -1/errno. Changes also invalidate the bounded process-local cache.
int menios_resolver_configure(const struct sockaddr_in* servers, size_t count);
void menios_resolver_flush(void);
#ifdef __cplusplus
}
#endif
#endif
