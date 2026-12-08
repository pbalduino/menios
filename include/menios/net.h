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

#endif
