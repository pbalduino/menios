#include <kernel/ipv4.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <string.h>

#define IP_HEADER 20
#define ICMP_HEADER 8
#define PING_SLOTS 16
#define IP_LOCAL 0x7f000001u

typedef struct {
  bool used, active, sent, complete;
  uint32_t token;
  uint64_t deadline, sent_at;
  net_ping_t request;
} ping_slot_t;

static net_route_t routes[NET_ROUTES];
static bool route_used[NET_ROUTES];
static void* route_owner[NET_ROUTES];
typedef struct {
  void* owner;
  unsigned route;
  uint64_t expires;
  net_dhcp_t data;
} dhcp_lease_t;
static dhcp_lease_t leases[NETDEV_MAX_DEVICES];
static void* policy_owner;
static net_policy_request_t policy_request;
static net_dns_t static_dns[NETDEV_MAX_DEVICES];
static net_ip_handler_t handlers[256];
static net_ip_error_t error_handlers[256];
static ping_slot_t pings[PING_SLOTS];
static uint32_t next_token;
static uint16_t identification;
static uint64_t next_error[NETDEV_MAX_DEVICES + 1];

uint16_t net_checksum(const void* data, size_t length) {
  const uint8_t* p = data;
  uint32_t sum = 0;
  while(length >= 2) {
    sum += net_read16(p);
    p += 2;
    length -= 2;
  }
  if(length) { sum += (uint16_t)p[0] << 8; }
  while(sum >> 16) { sum = (sum & 0xffff) + (sum >> 16); }
  return (uint16_t)~sum;
}

static bool local_address(uint32_t address, unsigned* interface) {
  if(address == IP_LOCAL) { *interface = NET_LOOPBACK; return true; }
  for(unsigned i = 0; i < netdev_count(); i++) {
    const net_config_t* c = net_config_locked(i);
    if(c->address && c->address == address) { *interface = i; return true; }
  }
  return false;
}

static int route_lookup_interface(uint32_t address, net_route_t* result, unsigned interface) {
  unsigned local;
  if(local_address(address, &local)) {
    *result = (net_route_t){.interface = NET_LOOPBACK, .destination = address, .netmask = 0xffffffff};
    return 0;
  }
  if(!net_ipv4_unicast(address)) { return -ENETUNREACH; }
  for(unsigned i = 0; i < netdev_count(); i++) {
    if(interface != NET_LOOPBACK && interface != i) { continue; }
    const net_config_t* c = net_config_locked(i);
    if(c->address && (address & c->netmask) == (c->address & c->netmask) && !net_on_link(c, address)) {
      return -ENETUNREACH;
    }
  }
  bool found = false;
  *result = (net_route_t){0};
  for(unsigned i = 0; i < netdev_count() + NET_ROUTES; i++) {
    net_route_t candidate;
    if(i < netdev_count()) {
      const net_config_t* c = net_config_locked(i);
      if(!c->address || !net_on_link(c, address)) { continue; }
      candidate = (net_route_t){.interface = i, .destination = c->address & c->netmask,
                                 .netmask = c->netmask};
    } else {
      unsigned slot = i - netdev_count();
      if(!route_used[slot]) { continue; }
      candidate = routes[slot];
    }
    if(interface != NET_LOOPBACK && candidate.interface != interface) { continue; }
    if((address & candidate.netmask) != candidate.destination) { continue; }
    if(!found || candidate.netmask > result->netmask ||
       (candidate.netmask == result->netmask && candidate.metric < result->metric)) {
      *result = candidate;
      found = true;
    }
  }
  return found ? 0 : -ENETUNREACH;
}

static int route_lookup(uint32_t address, net_route_t* result) {
  return route_lookup_interface(address, result, NET_LOOPBACK);
}

int net_route_control(unsigned long op, net_route_t* route) {
  if(!route) { return -EINVAL; }
  if(op != NET_ROUTE_LOOKUP && route->index >= NET_ROUTES) { return -EINVAL; }
  uint64_t flags = net_lock();
  int rc = 0;
  unsigned index = route->index;
  if((op == NET_ROUTE_SET || op == NET_ROUTE_DELETE) &&
     (route_owner[index] || (route_used[index] && net_dhcp_owned_locked(routes[index].interface)) ||
      (op == NET_ROUTE_SET && net_dhcp_owned_locked(route->interface)))) {
    rc = -EBUSY;
  } else if(op == NET_ROUTE_LOOKUP) {
    rc = route_lookup(route->destination, route);
  } else if(op == NET_ROUTE_GET) {
    if(!route_used[index]) { rc = -ENOENT; }
    else { *route = routes[index]; }
  } else if(op == NET_ROUTE_DELETE) {
    route_used[index] = false;
  } else if(op == NET_ROUTE_SET) {
    const net_config_t* c = net_config_locked(route->interface);
    if(!c || !c->address) { rc = -EADDRNOTAVAIL; }
    else if((route->netmask && !net_mask_valid(route->netmask)) ||
            (route->destination & route->netmask) != route->destination ||
            (route->gateway && (!net_on_link(c, route->gateway) || route->gateway == c->address))) {
      rc = -EINVAL;
    } else {
      routes[index] = *route;
      route_used[index] = true;
    }
  } else { rc = -EINVAL; }
  net_unlock(flags);
  return rc;
}

static void ip_input(unsigned index, const uint8_t* packet, size_t length, bool link_broadcast);

bool net_ipv4_local_locked(uint32_t address) {
  unsigned index;
  return local_address(address, &index);
}

int net_ipv4_select_locked(uint32_t destination, uint32_t requested_source, unsigned interface,
                           bool broadcast_allowed, net_route_t* route, uint32_t* source) {
  const net_config_t* c = net_config_locked(interface);
  bool broadcast_ip = destination == 0xffffffffu ||
    (c && c->address && c->netmask < 0xfffffffeu && destination == (c->address | ~c->netmask));
  if(broadcast_ip) {
    if(!broadcast_allowed) { return -EACCES; }
    if(!c) { return -ENODEV; } // Broadcast must name an interface, even before DHCP.
    *route = (net_route_t){.interface=interface};
    *source = c->address;
  } else {
    int rc = route_lookup_interface(destination, route, interface);
    if(rc) { return rc; }
    if(interface != NET_LOOPBACK && route->interface != NET_LOOPBACK && interface != route->interface) {
      return -ENETUNREACH;
    }
    *source = route->interface == NET_LOOPBACK ? destination : net_config_locked(route->interface)->address;
  }
  if(requested_source) {
    if(!net_ipv4_local_locked(requested_source)) { return -EADDRNOTAVAIL; }
    if(route->interface != NET_LOOPBACK && requested_source != *source) { return -EADDRNOTAVAIL; }
    *source = requested_source;
  }
  return 0;
}

int net_ipv4_emit_locked(const net_route_t* selected, uint32_t source, uint32_t destination,
                         uint8_t protocol, const void* data, size_t length) {
  if(length > NET_MTU - IP_HEADER) { return -EMSGSIZE; }
  if(!data && length) { return -EINVAL; }
  net_route_t route = *selected;
  uint8_t mac[6];
  int rc;
  if(route.interface != NET_LOOPBACK) {
    const net_config_t* c = net_config_locked(route.interface);
    if(!c) { return -ENODEV; }
    if(destination == 0xffffffffu || (c->address && c->netmask < 0xfffffffeu &&
       destination == (c->address | ~c->netmask))) { memset(mac, 255, 6); }
    else {
      rc = net_arp_resolve_locked(route.interface, route.gateway ? route.gateway : destination, mac);
      if(rc) { return rc; }
    }
  }
  uint8_t packet[NET_MTU] = {0};
  packet[0] = 0x45;
  net_write16(packet + 2, length + IP_HEADER);
  net_write16(packet + 4, ++identification);
  net_write16(packet + 6, 0x4000); // DF: fragmentation is explicitly deferred.
  packet[8] = 64;
  packet[9] = protocol;
  net_write32(packet + 12, source);
  net_write32(packet + 16, destination);
  net_write16(packet + 10, net_checksum(packet, IP_HEADER));
  memcpy(packet + IP_HEADER, data, length);
  if(route.interface == NET_LOOPBACK) {
    ip_input(NET_LOOPBACK, packet, length + IP_HEADER, false);
    return 0;
  }
  return net_ethernet_send_locked(route.interface, mac, NET_ETH_IPV4, packet, length + IP_HEADER);
}

static int ip_send(uint32_t destination, uint8_t protocol, const void* data, size_t length, uint32_t source_hint) {
  if(length > NET_MTU - IP_HEADER) { return -EMSGSIZE; }
  net_route_t route;
  int rc = route_lookup(destination, &route);
  if(rc) { return rc; }
  uint32_t source = source_hint ? source_hint : route.interface == NET_LOOPBACK ? destination
    : net_config_locked(route.interface)->address;
  return net_ipv4_emit_locked(&route, source, destination, protocol, data, length);
}

int net_ipv4_errors(uint8_t protocol, net_ip_error_t handler) {
  uint64_t flags = net_lock();
  int rc = error_handlers[protocol] ? -EEXIST : 0;
  if(!rc) { error_handlers[protocol] = handler; }
  net_unlock(flags);
  return rc;
}

int net_ipv4_send(uint32_t destination, uint8_t protocol, const void* data, size_t length) {
  uint64_t flags = net_lock();
  int rc = ip_send(destination, protocol, data, length, 0);
  net_unlock(flags);
  return rc;
}

int net_ipv4_register(uint8_t protocol, net_ip_handler_t handler) {
  if(protocol == 1 || !handler) { return -EINVAL; }
  uint64_t flags = net_lock();
  int rc = handlers[protocol] ? -EEXIST : 0;
  if(!rc) { handlers[protocol] = handler; }
  net_unlock(flags);
  return rc;
}

static void ping_complete(ping_slot_t* ping, int result) {
  ping->request.result = result;
  ping->request.elapsed_us = ping->sent ? (ns_from_boot() - ping->sent_at) / 1000 : 0;
  ping->active = false;
  ping->complete = true;
}

static void icmp_input(unsigned index, uint32_t source, uint32_t destination, const uint8_t* data, size_t length,
                        bool link_broadcast) {
  (void)index;
  if(length < ICMP_HEADER || net_checksum(data, length)) { return; }
  if(data[0] == 8 && data[1] == 0 && !link_broadcast) {
    uint8_t reply[NET_MTU - IP_HEADER];
    memcpy(reply, data, length);
    reply[0] = 0;
    reply[2] = reply[3] = 0;
    net_write16(reply + 2, net_checksum(reply, length));
    (void)ip_send(source, 1, reply, length, destination);
  } else if(data[0] == 0 && data[1] == 0) {
    uint32_t token = net_read32(data + 4);
    for(unsigned i = 0; i < PING_SLOTS; i++) {
      ping_slot_t* ping = &pings[i];
      if(!ping->active || !ping->sent || ping->token != token || ping->request.destination != source ||
         length != ping->request.payload_size + ICMP_HEADER) { continue; }
      for(size_t j = ICMP_HEADER; j < length; j++) {
        if(data[j] != (uint8_t)(token + j)) { return; }
      }
      ping_complete(ping, 0);
    }
  } else if((data[0] == 3 || data[0] == 11) && length >= 36) {
    const uint8_t* quote = data + ICMP_HEADER;
    unsigned local;
    if(quote[0] != 0x45 || net_checksum(quote, IP_HEADER) ||
       net_read16(quote + 2) < 28 || (net_read16(quote + 6) & ~0x4000u) ||
       !local_address(net_read32(quote + 12), &local)) { return; }
    if(error_handlers[quote[9]]) {
      int error = data[0] == 11 ? ETIMEDOUT : data[1] == 3 ? ECONNREFUSED :
        data[1] == 4 ? EMSGSIZE : EHOSTUNREACH;
      error_handlers[quote[9]](net_read32(quote + 12), net_read32(quote + 16),
                               quote + 20, length - 28, error);
    }
    if(quote[9] != 1 || quote[20] != 8 || quote[21] != 0) { return; }
    uint32_t token = net_read32(quote + 24);
    for(unsigned i = 0; i < PING_SLOTS; i++) {
      ping_slot_t* ping = &pings[i];
      if(ping->active && ping->sent && ping->token == token &&
         ping->request.destination == net_read32(quote + 16)) {
        ping_complete(ping, data[0] == 3 ? -EHOSTUNREACH : -ETIMEDOUT);
      }
    }
  }
}

static void ip_input(unsigned index, const uint8_t* packet, size_t length, bool link_broadcast) {
  if(length < IP_HEADER || packet[0] != 0x45 || net_checksum(packet, IP_HEADER) || !packet[8] ||
     (net_read16(packet + 6) & ~0x4000u)) { return; }
  size_t total = net_read16(packet + 2);
  if(total < IP_HEADER || total > length || total > NET_MTU) { return; }
  uint32_t source = net_read32(packet + 12), destination = net_read32(packet + 16);
  unsigned local;
  const net_config_t* incoming = net_config_locked(index);
  bool broadcast_ip = packet[9] == 17 && incoming && (destination == 0xffffffffu ||
    (incoming->address && incoming->netmask < 0xfffffffeu &&
     destination == (incoming->address | ~incoming->netmask)));
  if(!broadcast_ip && !local_address(destination, &local)) { return; } // Never forward.
  if(index != NET_LOOPBACK) {
    const net_config_t* c = net_config_locked(index);
    if(!c || (!broadcast_ip && destination != c->address) ||
       (!(broadcast_ip && source == 0) && !net_ipv4_unicast(source)) || local_address(source, &local) ||
       (c->address && source && (source & c->netmask) == (c->address & c->netmask) && !net_on_link(c, source))) { return; }
  } else if(source != IP_LOCAL && !local_address(source, &local)) { return; }
  const uint8_t* payload = packet + IP_HEADER;
  size_t payload_length = total - IP_HEADER;
  if(packet[9] == 1) {
    icmp_input(index, source, destination, payload, payload_length, link_broadcast); return;
  }
  int result = handlers[packet[9]] ? handlers[packet[9]](index, source, destination, payload, payload_length) : -EPROTONOSUPPORT;
  if(result && !link_broadcast && !broadcast_ip) {
    unsigned limit_index = index == NET_LOOPBACK ? NETDEV_MAX_DEVICES : index;
    uint64_t now = ns_from_boot();
    if(now < next_error[limit_index]) { return; }
    next_error[limit_index] = now + 100000000ull; // At most 10 errors/sec/interface.
    uint8_t error[ICMP_HEADER + IP_HEADER + 8] = {3, result == -ENOENT ? 3 : 2};
    size_t quoted = total < IP_HEADER + 8 ? total : IP_HEADER + 8;
    memcpy(error + ICMP_HEADER, packet, quoted);
    net_write16(error + 2, net_checksum(error, ICMP_HEADER + quoted));
    (void)ip_send(source, 1, error, ICMP_HEADER + quoted, destination);
  }
}

static void configuration_changed(unsigned index) {
  memset(&static_dns[index],0,sizeof(static_dns[index]));
  for(unsigned i = 0; i < NET_ROUTES; i++) {
    if(route_used[i] && routes[i].interface == index) { route_used[i] = false; }
  }
  // Route/source identity may have changed for any in-flight diagnostic.
  for(unsigned i = 0; i < PING_SLOTS; i++) {
    if(pings[i].active) { ping_complete(&pings[i], -ENETRESET); }
  }
}

static void ping_tick(void) {
  uint64_t now = ns_from_boot();
  for(unsigned i = 0; i < PING_SLOTS; i++) {
    ping_slot_t* ping = &pings[i];
    if(!ping->active) { continue; }
    if(now >= ping->deadline) { ping_complete(ping, -ETIMEDOUT); continue; }
    if(ping->sent) { continue; }
    uint8_t message[NET_MTU - IP_HEADER] = {8, 0};
    size_t length = ICMP_HEADER + ping->request.payload_size;
    net_write32(message + 4, ping->token);
    for(size_t j = ICMP_HEADER; j < length; j++) { message[j] = (uint8_t)(ping->token + j); }
    net_write16(message + 2, net_checksum(message, length));
    // Publish before sending: loopback can synchronously deliver the reply.
    ping->sent = true;
    ping->sent_at = now;
    int rc = ip_send(ping->request.destination, 1, message, length, 0);
    if(rc == -EAGAIN) { ping->sent = false; }
    else if(rc) { ping_complete(ping, rc); }
  }
}

void* net_ping_open(void) {
  uint64_t flags = net_lock();
  ping_slot_t* slot = NULL;
  for(unsigned i = 0; i < PING_SLOTS; i++) {
    if(!pings[i].used) {
      slot = &pings[i];
      *slot = (ping_slot_t){.used = true};
      break;
    }
  }
  net_unlock(flags);
  return slot;
}

void net_ping_close(void* handle) {
  uint64_t flags = net_lock();
  memset(handle, 0, sizeof(ping_slot_t));
  net_unlock(flags);
}

int net_ping_control(void* handle, unsigned long op, net_ping_t* request) {
  if(!handle || !request) { return -EINVAL; }
  uint64_t flags = net_lock();
  ping_slot_t* slot = handle;
  int rc = 0;
  if(op == NET_PING_START) {
    if(slot->active) { rc = -EBUSY; }
    else if(request->timeout_ms == 0 || request->timeout_ms > 10000 ||
            request->payload_size > NET_MTU - IP_HEADER - ICMP_HEADER) { rc = -EINVAL; }
    else {
      *slot = (ping_slot_t){.used = true, .active = true, .token = ++next_token, .request = *request,
        .deadline = ns_from_boot() + (uint64_t)request->timeout_ms * 1000000};
      slot->request.result = -EINPROGRESS;
      slot->request.elapsed_us = 0;
      ping_tick();
    }
  } else if(op == NET_PING_GET) {
    if(!slot->complete) { rc = slot->active ? -EAGAIN : -ENOENT; }
    else { *request = slot->request; }
  } else { rc = -EINVAL; }
  net_unlock(flags);
  return rc;
}

void net_ipv4_initialize(void) {
  net_protocol_attach(ip_input, configuration_changed);
  net_protocol_timer(ping_tick);
}

// The lease owner is an open file description, not a PID. Final close therefore
// also handles failed starts, signals, fork/dup and abnormal client termination.
bool net_dhcp_owned_locked(unsigned interface) {
  return interface < NETDEV_MAX_DEVICES && leases[interface].owner != NULL;
}
static void dhcp_clear_locked(unsigned index) {
  dhcp_lease_t* lease = &leases[index];
  if(lease->data.address) {
    net_config_t empty = {.interface=index};
    net_configure_locked(&empty);
  }
  route_used[lease->route] = false;
  unsigned stop = lease->data.stop_requested;
  lease->data = (net_dhcp_t){.interface=index,.state=NET_DHCP_WAITING,.stop_requested=stop};
  lease->expires = 0;
}
static void dhcp_link_locked(unsigned index, net_dhcp_t* data) {
  netdev_t* dev = netdev_get(index);
  uint64_t flags = netdev_lock(dev);
  data->link_up = dev->running && dev->link_up;
  data->link_changes = dev->stats.link_changes;
  memcpy(data->mac, dev->mac, sizeof(data->mac));
  netdev_unlock(dev, flags);
}
static void dhcp_expire_locked(unsigned index) {
  dhcp_lease_t* lease = &leases[index];
  if(!lease->owner || !lease->data.address) { return; }
  net_dhcp_t link = {0}; dhcp_link_locked(index, &link);
  if(!link.link_up || link.link_changes != lease->data.link_changes || (uint64_t)ns_from_boot() >= lease->expires) {
    dhcp_clear_locked(index);
  }
}
void net_dhcp_poll(void) {
  uint64_t flags = net_lock();
  for(unsigned i = 0; i < netdev_count(); i++) { dhcp_expire_locked(i); }
  net_unlock(flags);
}
static void dhcp_drop_locked(unsigned index) {
  dhcp_clear_locked(index);
  route_owner[leases[index].route]=NULL;
  memset(&leases[index],0,sizeof(leases[index]));
}
void net_dhcp_close(void* owner) {
  uint64_t flags = net_lock();
  for(unsigned i = 0; i < netdev_count(); i++) {
    if(leases[i].owner == owner && owner) {
      dhcp_drop_locked(i);
    }
  }
  net_unlock(flags);
}
int net_dhcp_control(void* owner, unsigned long op, net_dhcp_t* data) {
  if(!data || !owner || data->reserved) { return -EINVAL; }
  unsigned index = data->interface;
  if(index >= netdev_count()) { return -ENODEV; }
  uint64_t flags = net_lock();
  dhcp_lease_t* lease = &leases[index];
  dhcp_expire_locked(index);
  int rc = 0;
  if(op == NET_DHCP_CLAIM) {
    if(owner==policy_owner) { rc = -EPERM; }
    else if(lease->owner) { rc = -EBUSY; }
    else if(net_config_locked(index)->address) { rc = -EADDRINUSE; }
    else {
      unsigned slot;
      for(slot = 0; slot < NET_ROUTES; slot++) {
        if(!route_used[slot] && !route_owner[slot]) { break; }
      }
      if(slot == NET_ROUTES) { rc = -ENOSPC; }
      else {
        *lease = (dhcp_lease_t){.owner=owner,.route=slot,.data={.interface=index,.state=NET_DHCP_WAITING}};
        route_owner[slot] = owner;
      }
    }
  } else if(op == NET_DHCP_STOP) {
    if(lease->owner) { lease->data.stop_requested = 1; }
  } else if(op == NET_DHCP_GET) {
    // Snapshot below, including live link state when the client has no lease.
  } else if(lease->owner != owner) { rc = -EPERM; }
  else if(op == NET_DHCP_DROP) { dhcp_drop_locked(index); }
  else if(op == NET_DHCP_CLEAR) { dhcp_clear_locked(index); }
  else if(op == NET_DHCP_STATE) {
    if(data->state < NET_DHCP_SELECTING || data->state > NET_DHCP_WAITING || data->state == NET_DHCP_BOUND ||
       ((data->state == NET_DHCP_RENEWING || data->state == NET_DHCP_REBINDING) && !lease->data.address)) {
      rc = -EINVAL;
    } else { lease->data.state = data->state; }
  } else if(op == NET_DHCP_APPLY) {
    net_dhcp_t link = {0}; dhcp_link_locked(index, &link);
    net_config_t config = {.interface=index,.address=data->address,.netmask=data->netmask};
    if(!link.link_up || link.link_changes != data->link_changes || lease->data.stop_requested) { rc = -ENETDOWN; }
    else if(!net_mask_valid(data->netmask) || !net_on_link(&config, data->address) ||
            !net_ipv4_unicast(data->server) || data->dns_count > NET_DHCP_DNS_MAX ||
            (data->gateway && (!net_on_link(&config, data->gateway) || data->gateway == data->address)) ||
            data->lease_seconds < 4 || !data->renewal_seconds ||
            data->renewal_seconds >= data->rebinding_seconds || data->rebinding_seconds >= data->lease_seconds) {
      rc = -EINVAL;
    } else {
      for(unsigned n = 0; n < data->dns_count; n++) {
        if(!net_ipv4_unicast(data->dns[n])) { rc = -EINVAL; }
      }
      if(!rc) {
        const net_config_t* old = net_config_locked(index);
        if(old->address != config.address || old->netmask != config.netmask) { net_configure_locked(&config); }
        routes[lease->route] = (net_route_t){.index=lease->route,.interface=index,
          .gateway=data->gateway,.metric=owner==policy_owner ?
          policy_request.applied.interfaces[index].metric : 100 + index};
        route_used[lease->route] = data->gateway != 0;
        lease->data = *data;
        lease->data.state = NET_DHCP_BOUND;
        lease->data.stop_requested = 0;
        lease->data.padding[0] = lease->data.padding[1] = 0;
        lease->expires = data->lease_seconds == UINT32_MAX ? UINT64_MAX :
          ns_from_boot() + (uint64_t)data->lease_seconds * 1000000000ull;
      }
    }
  } else { rc = -EINVAL; }
  if(!rc) {
    *data = lease->data;
    data->interface = index;
    dhcp_link_locked(index, data);
    uint64_t now = ns_from_boot();
    data->remaining_ms = lease->expires > now ? (lease->expires - now) / 1000000 : 0;
  }
  net_unlock(flags);
  return rc;
}

// Policy requests are bounded and serialized. The userspace service prepares
// sockets first; COMMIT validates resource ownership again under net_lock before
// changing any address, route or DNS state.
static int policy_validate(const net_policy_t* policy) {
  if(policy->version!=NET_POLICY_VERSION || policy->reserved) { return -EINVAL; }
  for(unsigned i=0;i<NET_POLICY_INTERFACES;i++) {
    const net_policy_interface_t* p=&policy->interfaces[i];
    if(p->method>NET_METHOD_DISABLED || p->metric>65535 || p->dns_count>NET_DHCP_DNS_MAX) { return -EINVAL; }
    if(p->method!=NET_METHOD_STATIC && (p->address || p->netmask || p->gateway)) { return -EINVAL; }
    if((p->method==NET_METHOD_KEEP || p->method==NET_METHOD_DISABLED) && (p->metric || p->dns_count)) {
      return -EINVAL;
    }
    for(unsigned j=0;j<NET_DHCP_DNS_MAX;j++) {
      if(j<p->dns_count ? !net_ipv4_unicast(p->dns[j]) : p->dns[j]!=0) { return -EINVAL; }
    }
    if(p->method==NET_METHOD_STATIC) {
      net_config_t config={.interface=i,.address=p->address,.netmask=p->netmask};
      if(!net_mask_valid(p->netmask) || !net_on_link(&config,p->address) ||
         (p->gateway && (!net_on_link(&config,p->gateway) || p->gateway==p->address))) { return -EINVAL; }
    }
  }
  return 0;
}
static bool policy_same(unsigned index, const net_policy_interface_t* next) {
  const net_policy_interface_t* old=&policy_request.applied.interfaces[index];
  if(memcmp(old,next,sizeof(*old))) { return false; }
  if(next->method==NET_METHOD_DHCP) {
    return leases[index].owner==policy_owner && !leases[index].data.stop_requested;
  }
  if(next->method==NET_METHOD_DISABLED) { return !net_config_locked(index)->address && !leases[index].owner; }
  if(next->method==NET_METHOD_STATIC) {
    const net_config_t* c=net_config_locked(index);
    if(c->address!=next->address || c->netmask!=next->netmask ||
       static_dns[index].count!=next->dns_count || memcmp(static_dns[index].addresses,next->dns,sizeof(next->dns))) {
      return false;
    }
  }
  return true;
}
static int policy_commit(void) {
  const net_policy_t* next=&policy_request.requested;
  int rc=policy_validate(next); if(rc) { return rc; }
  unsigned slots[NET_POLICY_INTERFACES]; bool available[NET_ROUTES];
  uint32_t changed=0;
  for(unsigned s=0;s<NET_ROUTES;s++) {
    available[s]=route_owner[s]==policy_owner || (!route_used[s] && !route_owner[s]);
  }
  for(unsigned i=0;i<netdev_count();i++) {
    const net_policy_interface_t* p=&next->interfaces[i];
    bool managed=p->method || policy_request.applied.interfaces[i].method;
    if(managed && leases[i].owner && leases[i].owner!=policy_owner) { return -EBUSY; }
    slots[i]=NET_ROUTES;
    if(p->method==NET_METHOD_DHCP || (p->method==NET_METHOD_STATIC && p->gateway)) {
      // Keep existing DHCP reservations when another NIC is added or removed.
      unsigned slot=leases[i].owner==policy_owner ? leases[i].route : NET_ROUTES;
      if(slot==NET_ROUTES || !available[slot]) {
        for(slot=0;slot<NET_ROUTES && !available[slot];slot++) {}
      }
      if(slot==NET_ROUTES) { return -ENOSPC; }
      available[slot]=false; slots[i]=slot;
    }
    if(managed && (!policy_same(i,p) || !policy_request.online)) { changed|=1u<<i; }
  }
  // Nothing below can fail: values, ownership and route capacity were checked.
  for(unsigned i=0;i<netdev_count();i++) {
    if(!(changed&(1u<<i))) { continue; }
    if(leases[i].owner==policy_owner) { dhcp_drop_locked(i); }
    net_config_t empty={.interface=i}; net_configure_locked(&empty);
  }
  for(unsigned s=0;s<NET_ROUTES;s++) {
    if(route_owner[s]==policy_owner) { route_owner[s]=NULL; route_used[s]=false; }
  }
  for(unsigned i=0;i<netdev_count();i++) {
    const net_policy_interface_t* p=&next->interfaces[i];
    if(p->method==NET_METHOD_DHCP) {
      if(changed&(1u<<i)) {
        leases[i]=(dhcp_lease_t){.owner=policy_owner,.data={.interface=i,.state=NET_DHCP_WAITING}};
      }
      leases[i].route=slots[i]; route_owner[slots[i]]=policy_owner;
      if(leases[i].data.address && leases[i].data.gateway) {
        routes[slots[i]]=(net_route_t){.index=slots[i],.interface=i,.gateway=leases[i].data.gateway,.metric=p->metric};
        route_used[slots[i]]=true;
      }
    } else if(p->method==NET_METHOD_STATIC) {
      if(changed&(1u<<i)) {
        net_config_t config={.interface=i,.address=p->address,.netmask=p->netmask}; net_configure_locked(&config);
      }
      static_dns[i]=(net_dns_t){.interface=i,.source=NET_DNS_STATIC,.count=p->dns_count};
      memcpy(static_dns[i].addresses,p->dns,sizeof(p->dns));
      if(p->gateway) {
        route_owner[slots[i]]=policy_owner; route_used[slots[i]]=true;
        routes[slots[i]]=(net_route_t){.index=slots[i],.interface=i,.gateway=p->gateway,.metric=p->metric};
      }
    }
  }
  policy_request.changed=changed;
  policy_request.applied=*next;
  policy_request.applied_generation=policy_request.generation;
  return 0;
}
int net_policy_control(void* owner, unsigned long op, net_policy_request_t* request) {
  if(!owner || !request) { return -EINVAL; }
  uint64_t flags=net_lock(); int rc=0;
  if(op==NET_POLICY_CLAIM) {
    if(policy_owner) { rc=-EBUSY; }
    else {
      for(unsigned i=0;i<netdev_count();i++) { if(leases[i].owner==owner) { rc=-EBUSY; } }
      if(!rc) { policy_owner=owner; policy_request.online=1; }
    }
  } else if(op==NET_POLICY_GET) {
    // Read-only snapshot, including the result of the most recent request.
  } else if(op==NET_POLICY_REQUEST) {
    if(!policy_owner) { rc=-ENXIO; }
    else if(policy_request.pending) { rc=-EBUSY; }
    else if(!(rc=policy_validate(&request->requested))) {
      policy_request.generation++;
      policy_request.requested=request->requested;
      policy_request.pending=1; policy_request.result=-EINPROGRESS;
    }
  } else if(op==NET_POLICY_COMMIT) {
    if(owner!=policy_owner) { rc=-EPERM; }
    else if(!policy_request.pending || request->generation!=policy_request.generation) { rc=-EAGAIN; }
    else if(request->result>0 || request->result < -4095) { rc=-EINVAL; }
    else {
      policy_request.result=request->result ? request->result : policy_commit();
      policy_request.pending=0;
    }
  } else { rc=-EINVAL; }
  if(!rc) { *request=policy_request; }
  net_unlock(flags); return rc;
}
void net_policy_close(void* owner) {
  uint64_t flags=net_lock();
  if(owner && owner==policy_owner) {
    for(unsigned i=0;i<netdev_count();i++) {
      if(leases[i].owner && leases[i].owner!=owner) { continue; }
      if(leases[i].owner==owner) { dhcp_drop_locked(i); }
      if(policy_request.applied.interfaces[i].method) {
        net_config_t empty={.interface=i}; net_configure_locked(&empty);
      }
    }
    for(unsigned s=0;s<NET_ROUTES;s++) {
      if(route_owner[s]==owner) { route_owner[s]=NULL; route_used[s]=false; }
    }
    policy_owner=NULL; policy_request.online=0;
    if(policy_request.pending) { policy_request.pending=0; policy_request.result=-EPIPE; }
  }
  net_unlock(flags);
}
int net_dns_get(net_dns_t* dns) {
  if(!dns || dns->interface>=netdev_count()) { return -ENODEV; }
  unsigned i=dns->interface;
  uint64_t flags=net_lock(); dhcp_expire_locked(i);
  *dns=(net_dns_t){.interface=i};
  if(net_config_locked(i)->address) {
    if(leases[i].owner && leases[i].data.address) {
      const net_policy_interface_t* policy=&policy_request.applied.interfaces[i];
      bool override=policy_owner && leases[i].owner==policy_owner && policy->dns_count;
      dns->source=override ? NET_DNS_OVERRIDE : NET_DNS_DHCP;
      dns->count=override ? policy->dns_count : leases[i].data.dns_count;
      memcpy(dns->addresses,override ? policy->dns : leases[i].data.dns,sizeof(dns->addresses));
    } else { *dns=static_dns[i]; dns->interface=i; }
  }
  if(!dns->count) { dns->source=NET_DNS_NONE; }
  net_unlock(flags); return 0;
}
