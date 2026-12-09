#ifndef MENIOS_INCLUDE_MENIOS_NET_H
#define MENIOS_INCLUDE_MENIOS_NET_H

#include <stdint.h>

// /dev/netctl ioctl ABI. IPv4 integers are host-order (10.0.2.15 = 0x0a00020f).
#define NET_CONFIG_SET 0x4e01ul
#define NET_CONFIG_GET 0x4e02ul
#define NET_ARP_RESOLVE 0x4e03ul
#define NET_ARP_GET 0x4e04ul
#define NET_ROUTE_SET 0x4e05ul
#define NET_ROUTE_GET 0x4e06ul
#define NET_ROUTE_DELETE 0x4e07ul
#define NET_PING_START 0x4e08ul
#define NET_PING_GET 0x4e09ul
#define NET_ROUTE_LOOKUP 0x4e0aul
#define NET_DHCP_CLAIM 0x4e0bul
#define NET_DHCP_APPLY 0x4e0cul
#define NET_DHCP_CLEAR 0x4e0dul
#define NET_DHCP_GET 0x4e0eul
#define NET_DHCP_STOP 0x4e0ful
#define NET_DHCP_STATE 0x4e10ul
#define NET_DHCP_OFF 0
#define NET_DHCP_SELECTING 1
#define NET_DHCP_REQUESTING 2
#define NET_DHCP_BOUND 3
#define NET_DHCP_RENEWING 4
#define NET_DHCP_REBINDING 5
#define NET_DHCP_WAITING 6
#define NET_DHCP_DNS_MAX 3
// CLAIM owns the interface until the final close of this /dev/netctl file.
// APPLY atomically installs the lease, its default route and effective DNS.
// CLEAR removes the lease but retains ownership; STOP requests owner shutdown.
// GET is readable by any caller. STATE/APPLY/CLEAR require the owning file.
typedef struct {
  uint32_t interface, state, address, netmask, gateway, server;
  uint32_t dns[NET_DHCP_DNS_MAX];
  uint32_t dns_count, lease_seconds, renewal_seconds, rebinding_seconds;
  uint32_t stop_requested, link_up, reserved;
  uint64_t link_changes, remaining_ms;
  uint8_t mac[6], padding[2];
} net_dhcp_t;

#define NET_DHCP_DROP 0x4e11ul
#define NET_POLICY_CLAIM 0x4e12ul
#define NET_POLICY_GET 0x4e13ul
#define NET_POLICY_REQUEST 0x4e14ul
#define NET_POLICY_COMMIT 0x4e15ul
#define NET_DNS_GET 0x4e16ul
#define NET_POLICY_VERSION 1
#define NET_POLICY_INTERFACES 4
#define NET_METHOD_KEEP 0
#define NET_METHOD_DHCP 1
#define NET_METHOD_STATIC 2
#define NET_METHOD_DISABLED 3
typedef struct {
  uint32_t method, address, netmask, gateway, metric, dns_count;
  uint32_t dns[NET_DHCP_DNS_MAX];
} net_policy_interface_t;
typedef struct {
  uint32_t version, reserved;
  net_policy_interface_t interfaces[NET_POLICY_INTERFACES];
} net_policy_t;
// One bounded request, processed by the owning network service. A completed
// result remains until the next request. Invalid requests never change applied.
typedef struct {
  uint64_t generation, applied_generation;
  uint32_t online, pending;
  int32_t result;
  uint32_t changed;
  net_policy_t requested, applied;
} net_policy_request_t;
#define NET_DNS_NONE 0
#define NET_DNS_STATIC 1
#define NET_DNS_DHCP 2
#define NET_DNS_OVERRIDE 3
typedef struct {
  uint32_t interface, source, count, addresses[NET_DHCP_DNS_MAX];
} net_dns_t;

#define NET_ROUTES 16
#define NET_LOOPBACK 0xffffffffu
#define NET_ARP_ENTRIES 16
#define NET_NEIGHBOR_EMPTY 0
#define NET_NEIGHBOR_PENDING 1
#define NET_NEIGHBOR_REACHABLE 2
#define NET_NEIGHBOR_FAILED 3

typedef struct {
  uint32_t interface;
  uint32_t address;
  uint32_t netmask;
  uint32_t reserved;
} net_config_t;

typedef struct {
  uint32_t interface;
  uint32_t address;
  uint32_t index;
  uint32_t state;
  uint8_t mac[6];
  uint8_t reserved[2];
  uint64_t remaining_ms;
} net_neighbor_t;

typedef struct {
  uint32_t index;
  uint32_t interface;
  uint32_t destination;
  uint32_t netmask;
  uint32_t gateway;
  uint32_t metric;
} net_route_t;

typedef struct {
  uint32_t destination;
  uint32_t timeout_ms;
  uint32_t payload_size;
  int32_t result;
  uint64_t elapsed_us;
} net_ping_t;

// Atomic read-only transport snapshot. IPv4 addresses and ports are host order.
#define NET_TCP_SNAPSHOT 0x4e17ul
#define NET_TCP_SNAPSHOT_VERSION 1u
#define NET_TCP_ROWS 80u
#define NET_TCP_STATE_CLOSED 0u
#define NET_TCP_STATE_LISTEN 1u
#define NET_TCP_STATE_SYN_SENT 2u
#define NET_TCP_STATE_SYN_RCVD 3u
#define NET_TCP_STATE_ESTABLISHED 4u
#define NET_TCP_STATE_FIN_WAIT_1 5u
#define NET_TCP_STATE_FIN_WAIT_2 6u
#define NET_TCP_STATE_CLOSE_WAIT 7u
#define NET_TCP_STATE_CLOSING 8u
#define NET_TCP_STATE_LAST_ACK 9u
#define NET_TCP_STATE_TIME_WAIT 10u
#define NET_TCP_STATE_BOUND 11u
typedef struct {
  uint32_t local_address, peer_address;
  uint16_t local_port, peer_port;
  uint32_t state, receive_bytes, send_bytes, pending, reserved;
} net_tcp_row_t;
typedef struct {
  uint32_t version, count;
  net_tcp_row_t rows[NET_TCP_ROWS];
} net_tcp_snapshot_t;

#endif
