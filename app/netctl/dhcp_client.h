#ifndef MENIOS_DHCP_CLIENT_H
#define MENIOS_DHCP_CLIENT_H
#include <menios/net.h>
#include <stdbool.h>
#include <stddef.h>
#define DHCP_PACKET_MAX 576
// Portable, bounded DHCP engine. Callbacks never retain packet/lease pointers.
typedef struct {
  int (*send)(void*, uint32_t destination, const void*, size_t);
  int (*apply)(void*, net_dhcp_t*);
  void (*clear)(void*);
  void (*state)(void*, unsigned);
} dhcp_ops_t;
typedef struct {
  dhcp_ops_t ops;
  void* context;
  net_dhcp_t lease, offer;
  uint8_t mac[6];
  uint32_t xid, random;
  unsigned state, attempts;
  bool link_up, link_seen;
  uint64_t link_changes, next, started, renew_at, rebind_at, expires;
} dhcp_client_t;
void dhcp_init(dhcp_client_t*, unsigned interface, const uint8_t mac[6], uint32_t seed,
               const dhcp_ops_t*, void* context);
void dhcp_tick(dhcp_client_t*, uint64_t now_ms, bool link_up, uint64_t link_changes);
void dhcp_input(dhcp_client_t*, const uint8_t* packet, size_t length, uint64_t now_ms);
void dhcp_stop(dhcp_client_t*, uint64_t now_ms);
#endif
