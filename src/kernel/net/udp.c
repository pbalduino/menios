#include <kernel/udp.h>
#include <kernel/ipv4.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <string.h>

#define UDP_RECENT 4
#define UDP_ERROR_WINDOW 30000000000ull

typedef struct {
  uint32_t source, destination;
  uint64_t expires;
  uint8_t header[8];
} udp_sent_t;
typedef struct {
  socket_endpoint_t* socket;
  unsigned interface, next_sent;
  bool broadcast;
  udp_sent_t sent[UDP_RECENT];
} udp_state_t;
static udp_state_t udp_endpoints[SOCKET_MAX_ENDPOINTS];

static uint32_t host_ip(uint32_t ip) {
  return net_read32((const uint8_t*)&ip);
}
static uint16_t udp_checksum(uint32_t source, uint32_t destination, const uint8_t* data, size_t length) {
  uint8_t pseudo[12 + NET_MTU - 20];
  net_write32(pseudo, source); net_write32(pseudo + 4, destination);
  pseudo[8] = 0; pseudo[9] = 17; net_write16(pseudo + 10, length);
  memcpy(pseudo + 12, data, length);
  return net_checksum(pseudo, length + 12);
}
static int udp_create(socket_endpoint_t* socket) {
  uint64_t flags = net_lock();
  int rc = -ENFILE;
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) {
    if(!udp_endpoints[i].socket) {
      udp_endpoints[i] = (udp_state_t){.socket=socket,.interface=NET_LOOPBACK};
      socket->transport = &udp_endpoints[i]; rc = 0; break;
    }
  }
  net_unlock(flags);
  return rc;
}
static void udp_destroy(socket_endpoint_t* socket) {
  uint64_t flags = net_lock();
  if(socket->transport) { memset(socket->transport, 0, sizeof(udp_state_t)); socket->transport = NULL; }
  net_unlock(flags);
}
static int udp_local(const struct sockaddr_in* address) {
  uint64_t flags = net_lock();
  int rc = net_ipv4_local_locked(host_ip(address->sin_addr.s_addr)) ? 0 : -EADDRNOTAVAIL;
  net_unlock(flags);
  return rc;
}
int udp_interface(socket_endpoint_t* socket, unsigned interface, bool broadcast) {
  uint64_t flags = net_lock();
  int rc = 0;
  if(interface != NET_LOOPBACK && !net_config_locked(interface)) { rc = -ENODEV; }
  else {
    udp_state_t* state = socket->transport;
    rc = socket_bind_interface(socket, interface == NET_LOOPBACK ? 0 : interface + 1);
    if(!rc) { state->interface = interface; state->broadcast = broadcast; }
  }
  net_unlock(flags);
  return rc;
}
static int udp_autobind(socket_endpoint_t* socket) {
  struct sockaddr_in local;
  socket_get_local(socket, &local);
  if(local.sin_port) { return 0; }
  int rc = socket_bind_endpoint(socket, &local);
  if(rc == -EINVAL) { socket_get_local(socket, &local); if(local.sin_port) { return 0; } }
  return rc;
}
static void udp_clear_queue(socket_endpoint_t* socket) {
  spinlock_lock(&socket->queue_lock);
  socket->queue_count = socket->queue_head = 0;
  spinlock_unlock(&socket->queue_lock);
  __atomic_store_n(&socket->error, 0, __ATOMIC_RELEASE);
}
static int udp_name(socket_endpoint_t* socket, struct sockaddr_in* address) {
  uint64_t flags = net_lock();
  socket_get_local(socket, address);
  struct sockaddr_in peer;
  int rc = 0;
  if(!address->sin_addr.s_addr && socket_get_peer(socket, &peer)) {
    udp_state_t* state = socket->transport;
    net_route_t route; uint32_t source;
    rc = net_ipv4_select_locked(host_ip(peer.sin_addr.s_addr), 0, state->interface, state->broadcast, &route, &source);
    if(!rc) { net_write32((uint8_t*)&address->sin_addr.s_addr, source); }
  }
  net_unlock(flags);
  return rc;
}
static int udp_option(socket_endpoint_t* socket, int option, bool set, int* value) {
  uint64_t flags = net_lock();
  udp_state_t* state = socket->transport;
  int rc = 0;
  if(option == SO_BROADCAST) {
    if(set) { state->broadcast = *value != 0; }
    else { *value = state->broadcast; }
  } else if(option == SO_BINDTOIFINDEX) {
    if(set) {
      if(*value < 0 || (unsigned)*value > netdev_count()) { rc = -ENODEV; }
      else {
        rc = socket_bind_interface(socket, *value);
        if(!rc) { state->interface = *value ? (unsigned)*value - 1 : NET_LOOPBACK; }
      }
    } else { *value = state->interface == NET_LOOPBACK ? 0 : state->interface + 1; }
  } else { rc = -ENOPROTOOPT; }
  net_unlock(flags);
  return rc;
}
static int udp_connect(socket_endpoint_t* socket, const struct sockaddr_in* peer) {
  if(peer->sin_family == AF_UNSPEC) {
    uint64_t flags = net_lock(); socket_set_peer(socket, NULL); udp_clear_queue(socket); net_unlock(flags); return 0;
  }
  if(!peer->sin_port) { return -EINVAL; }
  int rc = udp_autobind(socket);
  if(rc) { return rc; }
  uint64_t flags = net_lock();
  udp_state_t* state = socket->transport;
  struct sockaddr_in local; socket_get_local(socket, &local);
  net_route_t route; uint32_t source;
  rc = net_ipv4_select_locked(host_ip(peer->sin_addr.s_addr), host_ip(local.sin_addr.s_addr),
                              state->interface, state->broadcast, &route, &source);
  if(!rc) { socket_set_peer(socket, peer); udp_clear_queue(socket); }
  net_unlock(flags);
  return rc;
}
static int64_t udp_send(socket_endpoint_t* socket, const void* data, size_t length,
                         const struct sockaddr_in* destination) {
  if(length > UDP_PAYLOAD_MAX) { return -EMSGSIZE; }
  if(length && !data) { return -EINVAL; }
  int rc = udp_autobind(socket);
  if(rc) { return rc; }
  uint64_t flags = net_lock();
  struct sockaddr_in local, peer;
  socket_get_local(socket, &local);
  if(destination) { peer = *destination; }
  else if(!socket_get_peer(socket, &peer)) { rc = -EDESTADDRREQ; goto done; }
  if(peer.sin_family != AF_INET || !peer.sin_port) { rc = -EINVAL; goto done; }
  rc = -__atomic_exchange_n(&socket->error, 0, __ATOMIC_ACQ_REL);
  if(rc) { goto done; }
  udp_state_t* state = socket->transport;
  net_route_t route; uint32_t source, target = host_ip(peer.sin_addr.s_addr);
  rc = net_ipv4_select_locked(target, host_ip(local.sin_addr.s_addr), state->interface,
                              state->broadcast, &route, &source);
  if(rc) { goto done; }
  uint8_t packet[8 + UDP_PAYLOAD_MAX] = {0};
  memcpy(packet, &local.sin_port, 2); memcpy(packet + 2, &peer.sin_port, 2);
  net_write16(packet + 4, length + 8);
  if(length) { memcpy(packet + 8, data, length); }
  uint16_t checksum = udp_checksum(source, target, packet, length + 8);
  net_write16(packet + 6, checksum ? checksum : 0xffff);
  udp_sent_t* sent = &state->sent[state->next_sent++ % UDP_RECENT];
  *sent = (udp_sent_t){.source=source,.destination=target,.expires=ns_from_boot()+UDP_ERROR_WINDOW};
  memcpy(sent->header, packet, 8); // Publish before synchronous loopback delivery.
  rc = net_ipv4_emit_locked(&route, source, target, 17, packet, length + 8);
  if(rc) { sent->expires = 0; }
done:
  net_unlock(flags);
  return rc ? rc : (int64_t)length;
}
static int64_t udp_receive(socket_endpoint_t* socket, void* data, size_t size, int options,
                            struct sockaddr_in* source) {
  int rc = udp_autobind(socket);
  if(rc) { return rc; }
  rc = -__atomic_exchange_n(&socket->error, 0, __ATOMIC_ACQ_REL);
  if(rc) { return rc; }
  uint64_t flags = net_lock();
  spinlock_lock(&socket->queue_lock);
  int64_t result = -EAGAIN;
  if(socket->queue_count) {
    socket_message_t* message = &socket->queue[socket->queue_head];
    size_t copied = size < message->length ? size : message->length;
    if(copied) { memcpy(data, message->data, copied); }
    if(source) { *source = message->address; }
    result = options & MSG_TRUNC ? message->length : copied;
    if(!(options & MSG_PEEK)) {
      socket->queue_head = (socket->queue_head + 1) % SOCKET_QUEUE_DEPTH;
      socket->queue_count--;
    }
  }
  spinlock_unlock(&socket->queue_lock);
  net_unlock(flags);
  return result;
}
static int udp_input(unsigned interface, uint32_t source, uint32_t destination,
                       const uint8_t* data, size_t length) {
  if(length < 8 || net_read16(data + 4) != length || !net_read16(data + 2) ||
     (net_read16(data + 6) && udp_checksum(source, destination, data, length))) { return 0; }
  struct sockaddr_in remote = {.sin_family=AF_INET};
  net_write32((uint8_t*)&remote.sin_addr.s_addr, source); memcpy(&remote.sin_port, data, 2);
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) {
    udp_state_t* state = &udp_endpoints[i];
    socket_endpoint_t* socket = state->socket;
    if(!socket || (state->interface != NET_LOOPBACK && state->interface != interface)) { continue; }
    struct sockaddr_in local, peer; socket_get_local(socket, &local);
    if(!local.sin_port || memcmp(&local.sin_port, data + 2, 2) ||
       (local.sin_addr.s_addr && host_ip(local.sin_addr.s_addr) != destination)) { continue; }
    if(socket_get_peer(socket, &peer) && (peer.sin_port != remote.sin_port ||
       peer.sin_addr.s_addr != remote.sin_addr.s_addr)) { continue; }
    int rc = socket_queue_push(socket, data + 8, length - 8, &remote);
    if(rc) { __atomic_store_n(&socket->error, ENOBUFS, __ATOMIC_RELEASE); socket_notify(socket, SOCKET_EVENT_READ); }
    return 0;
  }
  return -ENOENT;
}
static void udp_error(uint32_t source, uint32_t destination, const uint8_t* quote, size_t length, int error) {
  if(length < 8) { return; }
  uint64_t now = ns_from_boot();
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) {
    udp_state_t* state = &udp_endpoints[i];
    if(!state->socket) { continue; }
    for(unsigned j = 0; j < UDP_RECENT; j++) {
      udp_sent_t* sent = &state->sent[j];
      if(sent->expires > now && sent->source == source && sent->destination == destination &&
         !memcmp(sent->header, quote, 8)) {
        sent->expires = 0;
        __atomic_store_n(&state->socket->error, error, __ATOMIC_RELEASE);
        socket_notify(state->socket, SOCKET_EVENT_READ | SOCKET_EVENT_WRITE);
        return;
      }
    }
  }
}
const socket_protocol_t udp_protocol = {.type=SOCK_DGRAM,.protocol=IPPROTO_UDP,.create=udp_create,
  .destroy=udp_destroy,.local_address=udp_local,.connect=udp_connect,.send=udp_send,.receive=udp_receive,
  .option=udp_option,.name=udp_name,.wait=socket_wait,.wake=socket_wake};
void net_udp_initialize(void) {
  net_ipv4_register(IPPROTO_UDP, udp_input);
  net_ipv4_errors(IPPROTO_UDP, udp_error);
  net_bootstrap_enable();
}
