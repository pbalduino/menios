#ifndef MENIOS_INCLUDE_KERNEL_IPV4_H
#define MENIOS_INCLUDE_KERNEL_IPV4_H

#include <kernel/net.h>

void net_ipv4_initialize(void);
uint16_t net_checksum(const void* data, size_t length);
int net_route_control(unsigned long operation, net_route_t* route);
int net_ipv4_send(uint32_t destination, uint8_t protocol, const void* data, size_t length);
// Registered at boot, callbacks run under net_lock; packet storage lasts for the call only.
typedef void (*net_ip_handler_t)(unsigned interface, uint32_t source, uint32_t destination,
                                 const uint8_t* data, size_t length);
int net_ipv4_register(uint8_t protocol, net_ip_handler_t handler);
void* net_ping_open(void);
void net_ping_close(void* handle);
int net_ping_control(void* handle, unsigned long operation, net_ping_t* ping);

#endif
