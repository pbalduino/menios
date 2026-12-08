#ifndef MENIOS_INCLUDE_ARPA_INET_H
#define MENIOS_INCLUDE_ARPA_INET_H
#include <netinet/in.h>
#define INET_ADDRSTRLEN 16
#ifdef __cplusplus
extern "C" {
#endif
int inet_pton(int family, const char* source, void* destination);
const char* inet_ntop(int family, const void* source, char* destination, socklen_t size);
#ifdef __cplusplus
}
#endif
#endif
