#ifndef MENIOS_INCLUDE_KERNEL_SOCKET_H
#define MENIOS_INCLUDE_KERNEL_SOCKET_H
#include <kernel/file.h>
#include <kernel/spinlock.h>
#include <kernel/syscall.h>
#include <netinet/in.h>

#define SOCKET_MAX_ENDPOINTS 64
#define SOCKET_MAX_PROTOCOLS 8
#define SOCKET_QUEUE_DEPTH 8
#define SOCKET_MESSAGE_MAX 1536
#define SOCKET_STREAM_MAX 8192
#define SOCKET_EVENT_READ 1
#define SOCKET_EVENT_WRITE 2
#define SOCKET_EVENT_HUP 4
#define SOCKET_EVENT_RDHUP 8

typedef struct socket_endpoint socket_endpoint_t;
// Registry entries live for the kernel lifetime. Callbacks receive kernel memory.
// send/receive never sleep: EAGAIN means retry via wait. Callbacks serialize their
// own transport state; no callback runs under the common registry/queue lock.
typedef struct socket_protocol {
  int type, protocol;
  int (*create)(socket_endpoint_t* socket);
  short (*poll)(socket_endpoint_t* socket);
  void (*destroy)(socket_endpoint_t* socket);
  int (*local_address)(const struct sockaddr_in* address);
  int (*connect)(socket_endpoint_t* socket, const struct sockaddr_in* address);
  int (*connect_status)(socket_endpoint_t* socket);
  int (*accept)(socket_endpoint_t* listener, socket_endpoint_t* child);
  int (*option)(socket_endpoint_t* socket, int option, bool set, int* value);
  int (*name)(socket_endpoint_t* socket, struct sockaddr_in* address);
  int (*listen)(socket_endpoint_t* socket, int backlog);
  int (*shutdown)(socket_endpoint_t* socket, int how);
  int64_t (*send)(socket_endpoint_t*, const void*, size_t, const struct sockaddr_in*);
  int64_t (*receive)(socket_endpoint_t*, void*, size_t, int, struct sockaddr_in*);
  // Atomically compare generation and register the waiter under the backend's
  // wait lock. Return immediately if generation changed. Deadline is absolute
  // monotonic ns (0 = infinite); return -EINTR / -EAGAIN for signal / timeout.
  // wake must synchronize with waiter registration. These hooks are paired.
  int (*wait)(socket_endpoint_t*, unsigned events, uint64_t generation, uint64_t deadline);
  void (*wake)(socket_endpoint_t*, unsigned events);
} socket_protocol_t;

typedef struct socket_message {
  struct sockaddr_in address;
  size_t length;
  unsigned char data[SOCKET_MESSAGE_MAX];
} socket_message_t;
struct socket_endpoint {
  file_t* file;
  const socket_protocol_t* protocol;
  void* transport;
  // Common address fields are private to the registry lock; use the helpers.
  struct sockaddr_in local, peer;
  bool bound, connected;
  unsigned bound_interface; // 0 = any, otherwise one-based NIC index (registry lock).
  unsigned status_flags;
  int error;
  uint64_t receive_timeout, send_timeout, generation;
  spinlock_t queue_lock;
  unsigned queue_head, queue_count;
  socket_message_t queue[SOCKET_QUEUE_DEPTH];
};

bool unix_socket_file(file_t* file);
int unix_socket_create(int type, int protocol, file_t** out);
int unix_socket_flags(file_t* file, int command, unsigned flags);
int64_t unix_socket_call(file_t* file, syscall_frame_t* frame);

int socket_protocol_register(const socket_protocol_t* protocol);
int socket_file_create(int family, int type, int protocol, file_t** out);
int socket_file_flags(file_t* file, int command, unsigned flags);
int socket_bind_interface(socket_endpoint_t* socket, unsigned interface);
int socket_bind_endpoint(socket_endpoint_t* socket, const struct sockaddr_in* address);
// A producer must hold a file reference, or a transport lifetime guarantee which
// destroy synchronously revokes before returning. No use after final close.
void socket_notify(socket_endpoint_t* socket, unsigned events);
void socket_adopt_endpoint(socket_endpoint_t*, const struct sockaddr_in* local, const struct sockaddr_in* peer);
void socket_set_peer(socket_endpoint_t* socket, const struct sockaddr_in* peer);
bool socket_get_peer(socket_endpoint_t* socket, struct sockaddr_in* peer);
void socket_get_local(socket_endpoint_t* socket, struct sockaddr_in* local);
int socket_queue_push(socket_endpoint_t*, const void*, size_t, const struct sockaddr_in*);
int64_t socket_queue_pop(socket_endpoint_t*, void*, size_t, int, struct sockaddr_in*);
int socket_wait(socket_endpoint_t*, unsigned events, uint64_t generation, uint64_t deadline);
void socket_wake(socket_endpoint_t*, unsigned events);
void socket_wait_poll(void);
uint64_t socket_syscall(syscall_frame_t* frame);
#endif
