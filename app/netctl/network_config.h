#ifndef MENIOS_NETWORK_CONFIG_H
#define MENIOS_NETWORK_CONFIG_H
#include <menios/net.h>
#include <stddef.h>
#define NETWORK_FILE_MAX 4096
#define NETWORK_LINE_MAX 256
typedef struct { unsigned line; int interface; const char* message; } network_error_t;
int network_parse(const char*, size_t, net_policy_t*, network_error_t*);
int network_load(const char*, net_policy_t*);
int netctl_network(int argc, char** argv);
int network_serve(void);
#endif
