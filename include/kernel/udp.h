#ifndef MENIOS_INCLUDE_KERNEL_UDP_H
#define MENIOS_INCLUDE_KERNEL_UDP_H
#include <kernel/socket.h>
#define UDP_PAYLOAD_MAX 1472
// Endpoint operations use kernel buffers and never block. EAGAIN is retryable;
// the caller retains the datagram. All transport state is protected by net_lock.
extern const socket_protocol_t udp_protocol;
void net_udp_initialize(void);
int udp_interface(socket_endpoint_t* socket, unsigned interface, bool broadcast);
#endif
