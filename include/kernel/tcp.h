#ifndef MENIOS_INCLUDE_KERNEL_TCP_H
#define MENIOS_INCLUDE_KERNEL_TCP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <menios/net.h>
#define NET_TCP_ENDPOINTS 64
#define NET_TCP_BACKLOG 8
#define NET_TCP_BUFFER 8192
#define NET_TCP_READ 1
#define NET_TCP_WRITE 2
// Opaque bounded endpoints. All *_locked calls require net_lock. Callbacks run
// under that lock and must not sleep or reenter TCP. Addresses/ports are host order.
typedef struct net_tcp net_tcp_t;
typedef void (*net_tcp_notify_t)(void* context, unsigned events, int error);
void net_tcp_initialize(void);
void net_tcp_poll(void);
int net_tcp_snapshot(net_tcp_snapshot_t*);
net_tcp_t* net_tcp_open_locked(void);
void net_tcp_observe_locked(net_tcp_t*, net_tcp_notify_t, void* context);
void net_tcp_close_locked(net_tcp_t*);
int net_tcp_bind_locked(net_tcp_t*, uint32_t address, uint16_t port, unsigned interface);
int net_tcp_listen_locked(net_tcp_t*, unsigned backlog);
int net_tcp_connect_locked(net_tcp_t*, uint32_t address, uint16_t port);
short net_tcp_ready_locked(net_tcp_t*);
int net_tcp_status_locked(net_tcp_t*); // 0 established, -EINPROGRESS, or terminal error
net_tcp_t* net_tcp_accept_locked(net_tcp_t*);
int net_tcp_name_locked(net_tcp_t*, bool peer, uint32_t* address, uint16_t* port);
int net_tcp_send_locked(net_tcp_t*, const void*, size_t);
int net_tcp_receive_locked(net_tcp_t*, void*, size_t, bool peek);
int net_tcp_shutdown_locked(net_tcp_t*, int how);
#endif
