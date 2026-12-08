#ifndef MENIOS_INCLUDE_KERNEL_IPV4_H
#define MENIOS_INCLUDE_KERNEL_IPV4_H

#include <kernel/net.h>

void net_ipv4_initialize(void);
uint16_t net_checksum(const void* data, size_t length);
int net_route_control(unsigned long operation, net_route_t* route);
int net_ipv4_send(uint32_t destination, uint8_t protocol, const void* data, size_t length);
// Boot-registered callbacks run under net_lock; packet storage lasts for the call.
// Return -ENOENT for an unbound port, 0 for handled or silently discarded packets.
typedef int (*net_ip_handler_t)(unsigned interface, uint32_t source, uint32_t destination,
                                 const uint8_t* data, size_t length);
int net_ipv4_register(uint8_t protocol, net_ip_handler_t handler);
// All these transport helpers require net_lock. Addresses use host byte order.
int net_ipv4_select_locked(uint32_t destination, uint32_t requested_source, unsigned interface,
                           bool broadcast, net_route_t* route, uint32_t* source);
int net_ipv4_emit_locked(const net_route_t* route, uint32_t source, uint32_t destination,
                         uint8_t protocol, const void* data, size_t length);
bool net_ipv4_local_locked(uint32_t address);
typedef void (*net_ip_error_t)(uint32_t source, uint32_t destination, const uint8_t* quote,
                              size_t length, int error);
int net_ipv4_errors(uint8_t protocol, net_ip_error_t handler);
void* net_ping_open(void);
void net_ping_close(void* handle);
int net_ping_control(void* handle, unsigned long operation, net_ping_t* ping);

#endif
