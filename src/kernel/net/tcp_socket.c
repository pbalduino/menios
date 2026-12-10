#include <poll.h>
#include <kernel/socket.h>
#include <kernel/tcp.h>
#include <kernel/ipv4.h>
#include <errno.h>
#include <string.h>

typedef struct {
  socket_endpoint_t* socket;
  net_tcp_t* endpoint;
  bool listening;
} tcp_socket_t;
static tcp_socket_t tcp_sockets[SOCKET_MAX_ENDPOINTS];

static void tcp_socket_notify(void* context, unsigned events, int error) {
  socket_endpoint_t* socket = context;
  tcp_socket_t* state = socket->transport;
  if(error) { __atomic_store_n(&socket->error, error, __ATOMIC_RELEASE); }
  else if(state && state->endpoint && !net_tcp_status_locked(state->endpoint)) {
    uint32_t address; uint16_t port;
    if(!net_tcp_name_locked(state->endpoint, true, &address, &port)) {
      struct sockaddr_in peer = {.sin_family=AF_INET};
      net_write32((uint8_t*)&peer.sin_addr.s_addr, address); net_write16((uint8_t*)&peer.sin_port, port);
      socket_set_peer(socket, &peer);
    }
  }
  short ready = state && state->endpoint ? net_tcp_ready_locked(state->endpoint) : 0;
  if(ready & POLLHUP) { events |= SOCKET_EVENT_HUP; }
  if(ready & POLLRDHUP) { events |= SOCKET_EVENT_RDHUP; }
  socket_notify(socket, events);
}
static int tcp_socket_create(socket_endpoint_t* socket) {
  uint64_t flags = net_lock(); int rc = -ENFILE;
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) {
    if(!tcp_sockets[i].socket) {
      tcp_sockets[i] = (tcp_socket_t){.socket=socket}; socket->transport = &tcp_sockets[i]; rc = 0; break;
    }
  }
  net_unlock(flags); return rc;
}
static void tcp_socket_destroy(socket_endpoint_t* socket) {
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  if(state) { net_tcp_close_locked(state->endpoint); memset(state, 0, sizeof(*state)); socket->transport = NULL; }
  net_unlock(flags);
}
static int tcp_socket_local(const struct sockaddr_in* local) {
  uint64_t flags = net_lock();
  int rc = net_ipv4_local_locked(net_read32((const uint8_t*)&local->sin_addr.s_addr)) ? 0 : -EADDRNOTAVAIL;
  net_unlock(flags); return rc;
}
static int tcp_socket_autobind(socket_endpoint_t* socket) {
  struct sockaddr_in local; socket_get_local(socket, &local);
  return local.sin_port ? 0 : socket_bind_endpoint(socket, &local);
}
static int tcp_socket_prepare(socket_endpoint_t* socket) {
  tcp_socket_t* state = socket->transport;
  if(state->endpoint) { return 0; }
  net_tcp_t* ep = net_tcp_open_locked();
  if(!ep) { return -ENOBUFS; }
  struct sockaddr_in local; socket_get_local(socket, &local);
  int rc = net_tcp_bind_locked(ep, net_read32((const uint8_t*)&local.sin_addr.s_addr),
                               net_read16((const uint8_t*)&local.sin_port), NET_LOOPBACK);
  if(rc) { net_tcp_close_locked(ep); return rc; }
  state->endpoint = ep; net_tcp_observe_locked(ep, tcp_socket_notify, socket); return 0;
}
static int tcp_socket_connect(socket_endpoint_t* socket, const struct sockaddr_in* peer) {
  if(peer->sin_family != AF_INET || !peer->sin_port) { return -EINVAL; }
  int rc = tcp_socket_autobind(socket);
  if(rc) { return rc; }
  uint64_t flags = net_lock();
  rc = tcp_socket_prepare(socket);
  if(!rc) {
    tcp_socket_t* state = socket->transport;
    rc = net_tcp_connect_locked(state->endpoint, net_read32((const uint8_t*)&peer->sin_addr.s_addr),
                                net_read16((const uint8_t*)&peer->sin_port));
  }
  net_unlock(flags); return rc;
}
static int tcp_socket_connect_status(socket_endpoint_t* socket) {
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  int rc = state->endpoint ? net_tcp_status_locked(state->endpoint) : -ENOTCONN;
  net_unlock(flags); return rc;
}
static int tcp_socket_listen(socket_endpoint_t* socket, int backlog) {
  int rc = tcp_socket_autobind(socket);
  if(rc) { return rc; }
  uint64_t flags = net_lock(); rc = tcp_socket_prepare(socket);
  tcp_socket_t* state = socket->transport;
  if(!rc) { rc = net_tcp_listen_locked(state->endpoint, backlog); }
  if(!rc) { state->listening = true; }
  net_unlock(flags); return rc;
}
static int tcp_socket_accept(socket_endpoint_t* socket, socket_endpoint_t* child) {
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  int rc = -EINVAL;
  if(state->listening) {
    net_tcp_t* ep = net_tcp_accept_locked(state->endpoint);
    rc = -EAGAIN;
    if(ep) {
      tcp_socket_t* adopted = child->transport; adopted->endpoint = ep;
      net_tcp_observe_locked(ep, tcp_socket_notify, child);
      rc = net_tcp_status_locked(ep);
      if(!rc) {
        struct sockaddr_in local = {.sin_family=AF_INET}, peer = {.sin_family=AF_INET};
        uint32_t address; uint16_t port;
        net_tcp_name_locked(ep, false, &address, &port);
        net_write32((uint8_t*)&local.sin_addr.s_addr, address); net_write16((uint8_t*)&local.sin_port, port);
        net_tcp_name_locked(ep, true, &address, &port);
        net_write32((uint8_t*)&peer.sin_addr.s_addr, address); net_write16((uint8_t*)&peer.sin_port, port);
        socket_adopt_endpoint(child, &local, &peer);
      } else { rc = -ECONNABORTED; }
    }
  }
  net_unlock(flags); return rc;
}
static int tcp_socket_name(socket_endpoint_t* socket, struct sockaddr_in* local) {
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  socket_get_local(socket, local);
  if(state->endpoint) {
    uint32_t address; uint16_t port;
    if(!net_tcp_name_locked(state->endpoint, false, &address, &port)) {
      net_write32((uint8_t*)&local->sin_addr.s_addr, address); net_write16((uint8_t*)&local->sin_port, port);
    }
  }
  net_unlock(flags); return 0;
}
static int tcp_socket_option(socket_endpoint_t* socket, int option, bool set, int* value) {
  if(option != SO_ACCEPTCONN || set) { return -ENOPROTOOPT; }
  uint64_t flags = net_lock(); *value = ((tcp_socket_t*)socket->transport)->listening;
  net_unlock(flags); return 0;
}
static int tcp_socket_shutdown(socket_endpoint_t* socket, int how) {
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  int rc = state->endpoint ? net_tcp_shutdown_locked(state->endpoint, how) : -ENOTCONN;
  net_unlock(flags); return rc;
}
static int64_t tcp_socket_send(socket_endpoint_t* socket, const void* data, size_t size,
                               const struct sockaddr_in* destination) {
  if(destination) { return -EISCONN; }
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  int rc = state->endpoint ? net_tcp_send_locked(state->endpoint, data, size) : -ENOTCONN;
  net_unlock(flags); return rc;
}
static int64_t tcp_socket_receive(socket_endpoint_t* socket, void* data, size_t size, int options,
                                  struct sockaddr_in* source) {
  if(options & ~MSG_PEEK) { return -EOPNOTSUPP; }
  uint64_t flags = net_lock(); tcp_socket_t* state = socket->transport;
  int rc = state->endpoint ? net_tcp_receive_locked(state->endpoint, data, size, options & MSG_PEEK) : -ENOTCONN;
  if(rc >= 0 && source) { socket_get_peer(socket, source); }
  net_unlock(flags); return rc;
}
static short tcp_socket_poll(socket_endpoint_t* socket) {
  uint64_t flags=net_lock();
  short result=net_tcp_ready_locked(((tcp_socket_t*)socket->transport)->endpoint);
  net_unlock(flags); return result;
}
const socket_protocol_t tcp_protocol = {
  .poll=tcp_socket_poll,
  .type=SOCK_STREAM,.protocol=IPPROTO_TCP,.create=tcp_socket_create,.destroy=tcp_socket_destroy,
  .local_address=tcp_socket_local,.connect=tcp_socket_connect,.connect_status=tcp_socket_connect_status,
  .listen=tcp_socket_listen,.accept=tcp_socket_accept,.name=tcp_socket_name,.option=tcp_socket_option,
  .shutdown=tcp_socket_shutdown,.send=tcp_socket_send,.receive=tcp_socket_receive,.wait=socket_wait,.wake=socket_wake
};
