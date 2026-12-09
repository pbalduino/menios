#include <kernel/tcp.h>
#include <kernel/ipv4.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <lwip/tcp.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/mem.h>
#include <lwip/memp.h>
#include <lwip/ip.h>

struct net_tcp {
  struct tcp_pcb* pcb;
  net_tcp_notify_t notify;
  void* context;
  struct net_tcp* pending[NET_TCP_BACKLOG];
  unsigned count, head, used, backlog;
  int error;
  uint32_t local_address, peer_address;
  uint16_t local_port, peer_port;
  bool allocated, listening, connecting, established, eof, read_closed, write_closed;
  uint8_t buffer[NET_TCP_BUFFER];
};
static net_tcp_t tcp_endpoints[NET_TCP_ENDPOINTS];
static struct netif tcp_interfaces[NETDEV_MAX_DEVICES + 1];
static uint64_t tcp_tick;
static bool tcp_initialized;
// Loopback must be deferred: tcp_output still owns its unsent/unacked lists when
// IP output returns. A synchronous ACK would reenter and corrupt those lists.
static struct { uint32_t source, destination; uint16_t length; uint8_t data[1480]; } tcp_loop[64];
static unsigned tcp_loop_head, tcp_loop_count;

void net_tcp_assert(const char* message, const char* file, unsigned line) {
  (void)message; (void)file; (void)line;
  __builtin_trap();
}
uint32_t net_tcp_random(void) {
  static uint64_t state = 0x9e3779b97f4a7c15ull;
  state ^= (uint64_t)ns_from_boot();
  state ^= state << 13; state ^= state >> 7; state ^= state << 17;
  return (uint32_t)(state ^ (state >> 32));
}
void tcp_timer_needed(void) {} // The network worker always drives tcp_tmr.
static int tcp_errno(err_t error) {
  switch(error) {
    case ERR_OK: return 0;
    case ERR_MEM: case ERR_BUF: return -ENOBUFS;
    case ERR_TIMEOUT: return -ETIMEDOUT;
    case ERR_RTE: return -ENETUNREACH;
    case ERR_USE: return -EADDRINUSE;
    case ERR_RST: return -ECONNRESET;
    case ERR_ABRT: return -ETIMEDOUT;
    case ERR_CLSD: case ERR_CONN: return -ENOTCONN;
    default: return -EINVAL;
  }
}
static struct netif* tcp_netif(unsigned index, uint32_t source) {
  unsigned slot = index == NET_LOOPBACK ? NETDEV_MAX_DEVICES : index;
  if(slot > NETDEV_MAX_DEVICES) { return NULL; }
  struct netif* nif = &tcp_interfaces[slot];
  nif->num = slot; nif->mtu = NET_MTU; nif->flags = NETIF_FLAG_UP | NETIF_FLAG_LINK_UP;
  nif->ip_addr.addr = lwip_htonl(source);
  const net_config_t* c = index == NET_LOOPBACK ? NULL : net_config_locked(index);
  nif->netmask.addr = lwip_htonl(c ? c->netmask : 0xff000000);
  return nif;
}
struct netif* netif_get_by_index(u8_t index) {
  if(!index || index > NETDEV_MAX_DEVICES + 1) { return NULL; }
  unsigned slot = index - 1;
  const net_config_t* c = slot == NETDEV_MAX_DEVICES ? NULL : net_config_locked(slot);
  return tcp_netif(slot == NETDEV_MAX_DEVICES ? NET_LOOPBACK : slot, c ? c->address : 0x7f000001);
}
struct netif* ip4_route_src(const ip4_addr_t* src, const ip4_addr_t* dst) {
  net_route_t route; uint32_t source, requested = src ? lwip_ntohl(src->addr) : 0;
  unsigned interface = NET_LOOPBACK;
  // A bound source identifies its NIC even when a different interface has the
  // preferred default route (e.g. per-interface recursive DNS servers).
  if(requested && requested != 0x7f000001) {
    for(unsigned i = 0; i < netdev_count(); i++) {
      const net_config_t* config = net_config_locked(i);
      if(config && config->address == requested) { interface = i; break; }
    }
  }
  if(net_ipv4_select_locked(lwip_ntohl(dst->addr), requested,
                            interface, false, &route, &source)) { return NULL; }
  return tcp_netif(route.interface, source);
}
struct netif* ip4_route(const ip4_addr_t* dst) { return ip4_route_src(NULL, dst); }
err_t ip4_output_if(struct pbuf* p, const ip4_addr_t* src, const ip4_addr_t* dst,
                    u8_t ttl, u8_t tos, u8_t proto, struct netif* nif) {
  (void)ttl; (void)tos;
  if(!src || !dst || !nif || proto != 6 || p->tot_len > 1480) { return ERR_VAL; }
  uint32_t source = lwip_ntohl(src->addr), destination = lwip_ntohl(dst->addr);
  net_route_t route;
  unsigned index = nif->num == NETDEV_MAX_DEVICES ? NET_LOOPBACK : nif->num;
  int rc = net_ipv4_select_locked(destination, source, index, false, &route, &source);
  if(rc) { return ERR_RTE; }
  uint8_t packet[1480];
  if(pbuf_copy_partial(p, packet, p->tot_len, 0) != p->tot_len) { return ERR_BUF; }
  if(route.interface == NET_LOOPBACK) {
    if(tcp_loop_count == 64) { return ERR_MEM; }
    unsigned slot = (tcp_loop_head + tcp_loop_count++) % 64;
    tcp_loop[slot].source = source; tcp_loop[slot].destination = destination;
    tcp_loop[slot].length = p->tot_len; memcpy(tcp_loop[slot].data, packet, p->tot_len);
    return ERR_OK;
  }
  rc = net_ipv4_emit_locked(&route, source, destination, 6, packet, p->tot_len);
  return !rc ? ERR_OK : rc == -EAGAIN || rc == -ENOBUFS ? ERR_MEM : ERR_RTE;
}
err_t ip4_output_if_src(struct pbuf* p, const ip4_addr_t* src, const ip4_addr_t* dst,
                        u8_t ttl, u8_t tos, u8_t proto, struct netif* nif) {
  return ip4_output_if(p, src, dst, ttl, tos, proto, nif);
}
static int tcp_packet(unsigned index, uint32_t source, uint32_t destination, const uint8_t* data, size_t length) {
  if(length < 20 || length > 1480) { return 0; }
  struct pbuf* p = pbuf_alloc(PBUF_RAW, length, PBUF_POOL);
  if(!p) { return 0; }
  if(pbuf_take(p, data, length) != ERR_OK) { pbuf_free(p); return 0; }
  struct netif* nif = tcp_netif(index, destination);
  ip_data.current_netif = ip_data.current_input_netif = nif;
  ip_data.current_iphdr_src.addr = lwip_htonl(source);
  ip_data.current_iphdr_dest.addr = lwip_htonl(destination);
  ip_data.current_ip_header_tot_len = 20;
  tcp_input(p, nif);
  memset(&ip_data, 0, sizeof(ip_data));
  // TIME_WAIT belongs to the protocol, not the file. lwIP may reclaim these
  // PCBs on timeout or pool pressure without an application error callback.
  for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
    net_tcp_t* ep = &tcp_endpoints[i];
    if(ep->pcb && ep->pcb->state == TIME_WAIT) {
      tcp_arg(ep->pcb, NULL); tcp_err(ep->pcb, NULL); tcp_recv(ep->pcb, NULL); tcp_sent(ep->pcb, NULL);
      ep->pcb = NULL; ep->eof = true;
    }
  }
  return 0;
}
static void tcp_notify(net_tcp_t* ep, unsigned events) {
  if(ep->notify) { ep->notify(ep->context, events, ep->error); }
}
static void tcp_failed(void* context, err_t error) {
  net_tcp_t* ep = context;
  ep->pcb = NULL;
  if(error == ERR_CLSD) { ep->eof = true; ep->error = 0; tcp_notify(ep, 3); return; }
  ep->error = ep->connecting && error == ERR_RST ? ECONNREFUSED : -tcp_errno(error);
  ep->connecting = false;
  tcp_notify(ep, NET_TCP_READ | NET_TCP_WRITE);
}
static err_t tcp_received(void* context, struct tcp_pcb* pcb, struct pbuf* p, err_t error) {
  (void)error;
  net_tcp_t* ep = context;
  if(!p) { ep->eof = true; tcp_notify(ep, NET_TCP_READ); return ERR_OK; }
  if(ep->read_closed) { tcp_recved(pcb, p->tot_len); pbuf_free(p); return ERR_OK; }
  if(p->tot_len > NET_TCP_BUFFER - ep->used) { return ERR_MEM; }
  for(struct pbuf* part = p; part; part = part->next) {
    const uint8_t* bytes = part->payload;
    for(unsigned i = 0; i < part->len; i++) { ep->buffer[(ep->head + ep->used++) % NET_TCP_BUFFER] = bytes[i]; }
  }
  pbuf_free(p); tcp_notify(ep, NET_TCP_READ); return ERR_OK;
}
static err_t tcp_acked(void* context, struct tcp_pcb* pcb, u16_t length) {
  (void)pcb; (void)length; tcp_notify(context, NET_TCP_WRITE); return ERR_OK;
}
static err_t tcp_connected_callback(void* context, struct tcp_pcb* pcb, err_t error) {
  (void)pcb;
  net_tcp_t* ep = context;
  ep->local_address = lwip_ntohl(pcb->local_ip.addr); ep->local_port = pcb->local_port;
  ep->peer_address = lwip_ntohl(pcb->remote_ip.addr); ep->peer_port = pcb->remote_port;
  ep->connecting = false; ep->established = error == ERR_OK; ep->error = -tcp_errno(error);
  tcp_notify(ep, NET_TCP_WRITE); return ERR_OK;
}
static net_tcp_t* tcp_slot(void) {
  for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
    if(!tcp_endpoints[i].allocated) {
      memset(&tcp_endpoints[i], 0, sizeof(tcp_endpoints[i]));
      tcp_endpoints[i].allocated = true; return &tcp_endpoints[i];
    }
  }
  return NULL;
}
static void tcp_callbacks(net_tcp_t* ep) {
  tcp_arg(ep->pcb, ep); tcp_err(ep->pcb, tcp_failed);
  tcp_recv(ep->pcb, tcp_received); tcp_sent(ep->pcb, tcp_acked);
  tcp_nagle_disable(ep->pcb);
}
static err_t tcp_accepted_callback(void* context, struct tcp_pcb* pcb, err_t error) {
  net_tcp_t* listener = context;
  if(error || listener->count >= listener->backlog) { tcp_abort(pcb); return ERR_ABRT; }
  net_tcp_t* ep = tcp_slot();
  if(!ep) { tcp_abort(pcb); return ERR_ABRT; }
  ep->pcb = pcb; ep->established = true; tcp_callbacks(ep);
  ep->local_address = lwip_ntohl(pcb->local_ip.addr); ep->local_port = pcb->local_port;
  ep->peer_address = lwip_ntohl(pcb->remote_ip.addr); ep->peer_port = pcb->remote_port;
  tcp_backlog_delayed(pcb);
  listener->pending[listener->count++] = ep;
  tcp_notify(listener, NET_TCP_READ); return ERR_OK;
}
void net_tcp_initialize(void) {
  if(tcp_initialized) { return; }
  mem_init(); memp_init(); tcp_init(); tcp_tick = ns_from_boot();
  net_ipv4_register(6, tcp_packet); tcp_initialized = true;
}
net_tcp_t* net_tcp_open_locked(void) {
  net_tcp_t* ep = tcp_slot();
  if(!ep) { return NULL; }
  ep->pcb = tcp_new();
  if(!ep->pcb) { ep->allocated = false; return NULL; }
  tcp_callbacks(ep); return ep;
}
void net_tcp_observe_locked(net_tcp_t* ep, net_tcp_notify_t notify, void* context) {
  ep->notify = notify; ep->context = context;
}
void net_tcp_close_locked(net_tcp_t* ep) {
  if(!ep) { return; }
  for(unsigned i = 0; i < ep->count; i++) { net_tcp_close_locked(ep->pending[i]); }
  if(ep->pcb) {
    struct tcp_pcb* pcb = ep->pcb;
    tcp_arg(pcb, NULL);
    if(!ep->listening) { tcp_err(pcb, NULL); tcp_recv(pcb, NULL); tcp_sent(pcb, NULL); }
    else { tcp_accept(pcb, NULL); }
    if(tcp_close(pcb) != ERR_OK) { tcp_abort(pcb); }
  }
  memset(ep, 0, sizeof(*ep));
}
int net_tcp_bind_locked(net_tcp_t* ep, uint32_t address, uint16_t port, unsigned interface) {
  if(!ep->pcb || ep->listening || ep->connecting || ep->established) { return -EINVAL; }
  if(interface != NET_LOOPBACK && !net_config_locked(interface)) { return -ENODEV; }
  ip_addr_t ip = {.addr=lwip_htonl(address)};
  int rc = tcp_errno(tcp_bind(ep->pcb, &ip, port));
  if(!rc && interface != NET_LOOPBACK) { tcp_bind_netif(ep->pcb, netif_get_by_index(interface + 1)); }
  if(!rc) { ep->local_address = address; ep->local_port = ep->pcb->local_port; }
  return rc;
}
int net_tcp_listen_locked(net_tcp_t* ep, unsigned backlog) {
  if(!ep->pcb || ep->connecting || ep->established) { return -EINVAL; }
  if(!backlog) { backlog = 1; }
  if(backlog > NET_TCP_BACKLOG) { backlog = NET_TCP_BACKLOG; }
  if(!ep->listening) {
    err_t error;
    struct tcp_pcb* pcb = tcp_listen_with_backlog_and_err(ep->pcb, backlog, &error);
    if(!pcb) { return tcp_errno(error); }
    ep->pcb = pcb; ep->listening = true; tcp_arg(pcb, ep); tcp_accept(pcb, tcp_accepted_callback);
  } else { tcp_backlog_set(ep->pcb, backlog); }
  ep->backlog = backlog; return 0;
}
int net_tcp_connect_locked(net_tcp_t* ep, uint32_t address, uint16_t port) {
  if(ep->error) { return -ep->error; }
  if(ep->connecting) { return -EALREADY; }
  if(ep->established) { return -EISCONN; }
  if(!ep->pcb || ep->listening || !port || (!net_ipv4_unicast(address) && address != 0x7f000001)) { return -EINVAL; }
  ip_addr_t ip = {.addr=lwip_htonl(address)};
  ep->connecting = true;
  int rc = tcp_errno(tcp_connect(ep->pcb, &ip, port, tcp_connected_callback));
  if(rc) { ep->connecting = false; return rc; }
  return -EINPROGRESS;
}
short net_tcp_ready_locked(net_tcp_t* ep) {
  if(!ep) { return POLLHUP|POLLOUT; }
  if(ep->error) { return POLLIN|POLLOUT|POLLERR|POLLHUP; }
  if(ep->listening) { return ep->count ? POLLIN : 0; }
  if(ep->connecting) { return 0; }
  if(!ep->established) { return POLLHUP|POLLOUT; }
  short events=0;
  if(ep->used || ep->eof || ep->read_closed) { events |= POLLIN; }
  if(ep->eof || ep->read_closed) { events |= POLLRDHUP; }
  if(ep->write_closed || (ep->pcb && tcp_sndbuf(ep->pcb) &&
                         ep->pcb->snd_queuelen < TCP_SND_QUEUELEN)) { events |= POLLOUT; }
  if((ep->eof || ep->read_closed) && ep->write_closed) { events |= POLLHUP; }
  return events;
}
int net_tcp_status_locked(net_tcp_t* ep) {
  if(ep->error) { return -ep->error; }
  return ep->connecting ? -EINPROGRESS : ep->established ? 0 : -ENOTCONN;
}
net_tcp_t* net_tcp_accept_locked(net_tcp_t* listener) {
  if(!listener->listening || !listener->count) { return NULL; }
  net_tcp_t* ep = listener->pending[0];
  memmove(listener->pending, listener->pending + 1, --listener->count * sizeof(ep));
  if(ep->pcb) { tcp_backlog_accepted(ep->pcb); }
  return ep;
}
int net_tcp_name_locked(net_tcp_t* ep, bool peer, uint32_t* address, uint16_t* port) {
  if(peer && !ep->established) { return -ENOTCONN; }
  *address = peer ? ep->peer_address : ep->local_address;
  *port = peer ? ep->peer_port : ep->local_port; return 0;
}
int net_tcp_send_locked(net_tcp_t* ep, const void* data, size_t length) {
  if(ep->write_closed) { return -EPIPE; }
  int rc = net_tcp_status_locked(ep);
  if(rc) { return rc == -EINPROGRESS ? -EAGAIN : rc; }
  if(!ep->pcb) { return -EPIPE; }
  if(!length) { return 0; }
  size_t size = tcp_sndbuf(ep->pcb);
  if(size > length) { size = length; }
  if(!size) { return -EAGAIN; }
  rc = tcp_errno(tcp_write(ep->pcb, data, size, TCP_WRITE_FLAG_COPY));
  if(rc) { return rc == -ENOBUFS ? -EAGAIN : rc; }
  tcp_output(ep->pcb); return size;
}
int net_tcp_receive_locked(net_tcp_t* ep, void* data, size_t size, bool peek) {
  if(ep->read_closed) { return 0; }
  if(!ep->established) { return ep->error ? -ep->error : ep->connecting ? -EAGAIN : -ENOTCONN; }
  if(!size) { return 0; }
  if(!ep->used) { return ep->error ? -ep->error : ep->eof ? 0 : -EAGAIN; }
  if(size > ep->used) { size = ep->used; }
  for(size_t i = 0; i < size; i++) { ((uint8_t*)data)[i] = ep->buffer[(ep->head + i) % NET_TCP_BUFFER]; }
  if(!peek) {
    ep->head = (ep->head + size) % NET_TCP_BUFFER; ep->used -= size;
    if(ep->pcb) { tcp_recved(ep->pcb, size); tcp_output(ep->pcb); }
  }
  return size;
}
int net_tcp_shutdown_locked(net_tcp_t* ep, int how) {
  if(how < 0 || how > 2) { return -EINVAL; }
  int rc = net_tcp_status_locked(ep);
  if(rc) { return rc; }
  if(how != 1 && !ep->read_closed) {
    if(ep->pcb && ep->used) { tcp_recved(ep->pcb, ep->used); }
    ep->read_closed = true; ep->used = 0;
  }
  // Keep the receive callback alive to discard/ack incoming data after SHUT_RD.
  // Calling lwIP shutdown(rx,tx) would free the PCB while this endpoint still owns it.
  if(how != 0 && !ep->write_closed) {
    rc = ep->pcb ? tcp_errno(tcp_shutdown(ep->pcb, 0, 1)) : -ENOTCONN;
    if(rc) { return rc; }
    ep->write_closed = true;
  }
  tcp_notify(ep, NET_TCP_READ | NET_TCP_WRITE); return 0;
}
void net_tcp_poll(void) {
  uint64_t flags = net_lock(), now = ns_from_boot();
  // Bounded work per poll, including a resumed or stalled worker.
  if(now - tcp_tick >= 250000000ull) { tcp_tick = now; tcp_tmr(); }
  for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
    net_tcp_t* ep = &tcp_endpoints[i];
    if(!ep->pcb || ep->listening) { continue; }
    uint32_t address = lwip_ntohl(ep->pcb->local_ip.addr);
    if(address && !net_ipv4_local_locked(address)) {
      tcp_abort(ep->pcb); ep->error = EADDRNOTAVAIL; tcp_notify(ep, NET_TCP_READ | NET_TCP_WRITE);
    } else if(ep->pcb->unsent) { tcp_output(ep->pcb); }
  }
  for(unsigned i = 0; i < 64 && tcp_loop_count; i++) {
    unsigned slot = tcp_loop_head;
    // Release the slot only after input: an ACK can enqueue more packets.
    tcp_packet(NET_LOOPBACK, tcp_loop[slot].source, tcp_loop[slot].destination,
               tcp_loop[slot].data, tcp_loop[slot].length);
    tcp_loop_head = (tcp_loop_head + 1) % 64; tcp_loop_count--;
  }
  net_unlock(flags);
}

_Static_assert(MEMP_NUM_TCP_PCB + MEMP_NUM_TCP_PCB_LISTEN <= NET_TCP_ROWS,
               "TCP diagnostic snapshot must hold every protocol PCB");

static unsigned tcp_public_state(enum tcp_state state) {
  switch(state) {
    case LISTEN: return NET_TCP_STATE_LISTEN;
    case SYN_SENT: return NET_TCP_STATE_SYN_SENT;
    case SYN_RCVD: return NET_TCP_STATE_SYN_RCVD;
    case ESTABLISHED: return NET_TCP_STATE_ESTABLISHED;
    case FIN_WAIT_1: return NET_TCP_STATE_FIN_WAIT_1;
    case FIN_WAIT_2: return NET_TCP_STATE_FIN_WAIT_2;
    case CLOSE_WAIT: return NET_TCP_STATE_CLOSE_WAIT;
    case CLOSING: return NET_TCP_STATE_CLOSING;
    case LAST_ACK: return NET_TCP_STATE_LAST_ACK;
    case TIME_WAIT: return NET_TCP_STATE_TIME_WAIT;
    default: return NET_TCP_STATE_CLOSED;
  }
}

int net_tcp_snapshot(net_tcp_snapshot_t* snapshot) {
  if(!snapshot || snapshot->version != NET_TCP_SNAPSHOT_VERSION) { return -EINVAL; }
  memset(snapshot, 0, sizeof(*snapshot));
  snapshot->version = NET_TCP_SNAPSHOT_VERSION;
  uint64_t flags = net_lock();
  struct tcp_pcb* lists[] = {tcp_bound_pcbs, tcp_active_pcbs, tcp_tw_pcbs};
  int result = 0;
  for(unsigned list = 0; list < 3; list++) {
    for(struct tcp_pcb* pcb = lists[list]; pcb; pcb = pcb->next) {
      if(snapshot->count == NET_TCP_ROWS) { result = -ENOSPC; goto done; }
      net_tcp_row_t* row = &snapshot->rows[snapshot->count++];
      row->local_address = lwip_ntohl(pcb->local_ip.addr); row->local_port = pcb->local_port;
      row->peer_address = lwip_ntohl(pcb->remote_ip.addr); row->peer_port = pcb->remote_port;
      row->state = list == 0 ? NET_TCP_STATE_BOUND : tcp_public_state(pcb->state);
      row->send_bytes = TCP_SND_BUF - tcp_sndbuf(pcb);
      for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
        if(tcp_endpoints[i].pcb == pcb) { row->receive_bytes = tcp_endpoints[i].used; break; }
      }
    }
  }
  // Listener PCBs are smaller: never read connection-only members from them.
  for(struct tcp_pcb_listen* pcb = tcp_listen_pcbs.listen_pcbs; pcb; pcb = pcb->next) {
    if(snapshot->count == NET_TCP_ROWS) { result = -ENOSPC; goto done; }
    net_tcp_row_t* row = &snapshot->rows[snapshot->count++];
    row->local_address = lwip_ntohl(pcb->local_ip.addr); row->local_port = pcb->local_port;
    row->state = NET_TCP_STATE_LISTEN;
    for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
      if(tcp_endpoints[i].pcb == (struct tcp_pcb*)pcb) { row->pending = tcp_endpoints[i].count; break; }
    }
  }
done:
  net_unlock(flags);
  return result;
}
