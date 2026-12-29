#include <kernel/socket.h>
#include <kernel/poll.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/signal.h>
#include <kernel/tsc.h>
#include <kernel/user_buffer.h>
#include <sys/time.h>
#include <errno.h>

_Static_assert(sizeof(struct sockaddr_in) == 16, "socket address ABI");
_Static_assert(sizeof(struct sockaddr) == 16, "socket address ABI");
static spinlock_t registry_lock;
static const socket_protocol_t* protocols[SOCKET_MAX_PROTOCOLS];
static socket_endpoint_t* endpoints[SOCKET_MAX_ENDPOINTS];
static unsigned ephemeral = 49152;
static const file_ops_t socket_file_ops, socket_stream_ops;
static int64_t socket_read(file_t*, void*, size_t);
static int64_t socket_write(file_t*, const void*, size_t);

static uint64_t lock(spinlock_t* mutex) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(mutex);
  return flags;
}
static void unlock(spinlock_t* mutex, uint64_t flags) {
  spinlock_unlock(mutex);
  interrupts_restore(flags);
}
static uint16_t port_network(unsigned port) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  return __builtin_bswap16(port);
#else
  return port;
#endif
}
int socket_protocol_register(const socket_protocol_t* protocol) {
  if(!protocol || (protocol->type != SOCK_DGRAM && protocol->type != SOCK_STREAM) ||
     protocol->protocol <= 0 || protocol->protocol > 255 || !protocol->destroy ||
     (!!protocol->wait != !!protocol->wake)) { return -EINVAL; }
  uint64_t flags = lock(&registry_lock);
  int free_index = -1, result = -ENOSPC;
  for(unsigned i = 0; i < SOCKET_MAX_PROTOCOLS; i++) {
    if(!protocols[i]) { free_index = i; }
    else if(protocols[i]->type == protocol->type && protocols[i]->protocol == protocol->protocol) {
      result = -EEXIST; goto done;
    }
  }
  if(free_index >= 0) { protocols[free_index] = protocol; result = 0; }
done:
  unlock(&registry_lock, flags);
  return result;
}
static void release(socket_endpoint_t* socket) {
  uint64_t flags = lock(&registry_lock);
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) {
    if(endpoints[i] == socket) { endpoints[i] = NULL; break; }
  }
  unlock(&registry_lock, flags);
  kfree(socket);
}
static int socket_close(file_t* file) {
  socket_endpoint_t* socket = file->private_data;
  socket->protocol->destroy(socket);
  release(socket);
  return 0;
}
static int socket_stat(file_t* file, struct stat* out) {
  (void)file;
  memset(out, 0, sizeof(*out));
  out->st_mode = S_IFSOCK | 0600;
  return 0;
}
static short socket_poll(file_t* file) {
  socket_endpoint_t* socket=file->private_data;
  short events=0;
  if(socket->protocol->poll) { events=socket->protocol->poll(socket); }
  else if(socket->protocol->type==SOCK_DGRAM) {
    uint64_t flags=lock(&socket->queue_lock);
    events=POLLOUT | (socket->queue_count ? POLLIN : 0);
    unlock(&socket->queue_lock,flags);
  } else { events=POLLERR; }
  if(__atomic_load_n(&socket->error,__ATOMIC_ACQUIRE)) { events |= POLLERR; }
  return events;
}
static const file_ops_t socket_file_ops = {.poll=socket_poll,.packet_max=SOCKET_MESSAGE_MAX,.packet_empty=true,
  .read=socket_read,.write=socket_write,.close=socket_close,.stat=socket_stat};

static const file_ops_t socket_stream_ops = {.poll=socket_poll,.stream_max=SOCKET_STREAM_MAX,.packet_empty=true,
  .read=socket_read,.write=socket_write,.close=socket_close,.stat=socket_stat};
static bool socket_file(file_t* file) {
  return file && (file->ops == &socket_file_ops || file->ops == &socket_stream_ops);
}

int socket_file_create(int family, int type, int protocol, file_t** out) {
  if(!out) { return -EINVAL; }
  *out = NULL;
  if(family == AF_UNIX) { return unix_socket_create(type, protocol, out); }
  if(family != AF_INET) { return -EAFNOSUPPORT; }
  unsigned options = type & (SOCK_NONBLOCK | SOCK_CLOEXEC);
  type &= ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
  if(type != SOCK_DGRAM && type != SOCK_STREAM) { return -ESOCKTNOSUPPORT; }
  if(protocol < 0 || protocol > 255) { return -EPROTONOSUPPORT; }
  if(!protocol) { protocol = type == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP; }
  const socket_protocol_t* ops = NULL;
  uint64_t flags = lock(&registry_lock);
  for(unsigned i = 0; i < SOCKET_MAX_PROTOCOLS; i++) {
    if(protocols[i] && protocols[i]->type == type && protocols[i]->protocol == protocol) { ops = protocols[i]; }
  }
  unlock(&registry_lock, flags);
  if(!ops) { return -EPROTONOSUPPORT; }
  socket_endpoint_t* socket = kmalloc(sizeof(*socket));
  if(!socket) { return -ENOMEM; }
  memset(socket, 0, sizeof(*socket));
  socket->protocol = ops;
  socket->local.sin_family = socket->peer.sin_family = AF_INET;
  socket->status_flags = options & SOCK_NONBLOCK;
  int slot = -1;
  flags = lock(&registry_lock);
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) { if(!endpoints[i]) { slot = i; break; } }
  if(slot >= 0) { endpoints[slot] = socket; }
  unlock(&registry_lock, flags);
  if(slot < 0) { kfree(socket); return -ENFILE; }
  socket->file = file_create(type == SOCK_STREAM ? &socket_stream_ops : &socket_file_ops, socket, FILE_MODE_READ | FILE_MODE_WRITE);
  if(!socket->file) { release(socket); return -ENOMEM; }
  int rc = ops->create ? ops->create(socket) : 0;
  // destroy must handle partially initialized transport state on create failure.
  if(rc < 0) { file_unref(socket->file); return rc; }
  *out = socket->file;
  return 0;
}
int socket_file_flags(file_t* file, int command, unsigned flags) {
  if(unix_socket_file(file)) { return unix_socket_flags(file, command, flags); }
  if(!socket_file(file)) { return -EINVAL; }
  socket_endpoint_t* socket = file->private_data;
  if(command == F_GETFL) { return O_RDWR | __atomic_load_n(&socket->status_flags, __ATOMIC_ACQUIRE); }
  if(command != F_SETFL || (flags & ~(O_ACCMODE | O_NONBLOCK))) { return -EINVAL; }
  __atomic_store_n(&socket->status_flags, flags & O_NONBLOCK, __ATOMIC_RELEASE);
  return 0;
}
static bool port_used(socket_endpoint_t* socket, const struct sockaddr_in* address) {
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; i++) {
    socket_endpoint_t* other = endpoints[i];
    if(other && other != socket && other->bound && other->protocol == socket->protocol &&
       other->local.sin_port == address->sin_port &&
       (!other->bound_interface || !socket->bound_interface || other->bound_interface == socket->bound_interface) &&
       (!other->local.sin_addr.s_addr || !address->sin_addr.s_addr ||
        other->local.sin_addr.s_addr == address->sin_addr.s_addr)) { return true; }
  }
  return false;
}
int socket_bind_interface(socket_endpoint_t* socket, unsigned interface) {
  uint64_t flags = lock(&registry_lock);
  unsigned previous = socket->bound_interface;
  socket->bound_interface = interface;
  int rc = socket->bound && port_used(socket, &socket->local) ? -EADDRINUSE : 0;
  if(rc) { socket->bound_interface = previous; }
  unlock(&registry_lock, flags);
  return rc;
}
int socket_bind_endpoint(socket_endpoint_t* socket, const struct sockaddr_in* address) {
  if(!socket || !address || address->sin_family != AF_INET) { return -EAFNOSUPPORT; }
  struct sockaddr_in local = {.sin_family=AF_INET,.sin_port=address->sin_port,.sin_addr=address->sin_addr};
  if(local.sin_addr.s_addr) {
    int rc = socket->protocol->local_address ? socket->protocol->local_address(&local) : -EADDRNOTAVAIL;
    if(rc < 0) { return rc; }
  }
  uint64_t flags = lock(&registry_lock);
  int result = -EINVAL;
  if(socket->bound) { goto done; }
  if(!local.sin_port) {
    unsigned attempts;
    for(attempts = 0; attempts < 16384; attempts++) {
      local.sin_port = port_network(ephemeral++);
      if(ephemeral > 65535) { ephemeral = 49152; }
      if(!port_used(socket, &local)) { break; }
    }
    if(attempts == 16384) { result = -EADDRINUSE; goto done; }
  } else if(port_used(socket, &local)) { result = -EADDRINUSE; goto done; }
  socket->local = local;
  socket->bound = true;
  result = 0;
done:
  unlock(&registry_lock, flags);
  return result;
}
void socket_adopt_endpoint(socket_endpoint_t* socket, const struct sockaddr_in* local,
                            const struct sockaddr_in* peer) {
  uint64_t flags = lock(&registry_lock);
  socket->local = *local; socket->peer = *peer; socket->bound = socket->connected = true;
  unlock(&registry_lock, flags);
}
void socket_set_peer(socket_endpoint_t* socket, const struct sockaddr_in* peer) {
  uint64_t flags = lock(&registry_lock);
  socket->peer = (struct sockaddr_in){.sin_family=AF_INET};
  socket->connected = peer != NULL;
  if(peer) { socket->peer.sin_port = peer->sin_port; socket->peer.sin_addr = peer->sin_addr; }
  unlock(&registry_lock, flags);
}
bool socket_get_peer(socket_endpoint_t* socket, struct sockaddr_in* peer) {
  uint64_t flags = lock(&registry_lock);
  bool connected = socket->connected;
  *peer = socket->peer;
  unlock(&registry_lock, flags);
  return connected;
}
void socket_get_local(socket_endpoint_t* socket, struct sockaddr_in* local) {
  uint64_t flags = lock(&registry_lock);
  *local = socket->local;
  unlock(&registry_lock, flags);
}
void socket_notify(socket_endpoint_t* socket, unsigned events) {
  __atomic_add_fetch(&socket->generation, 1, __ATOMIC_RELEASE);
  short changes = 0;
  if(events & SOCKET_EVENT_READ) { changes |= POLLIN; }
  if(events & SOCKET_EVENT_WRITE) { changes |= POLLOUT; }
  if(events & SOCKET_EVENT_HUP) { changes |= POLLHUP; }
  if(events & SOCKET_EVENT_RDHUP) { changes |= POLLRDHUP; }
  if(__atomic_load_n(&socket->error, __ATOMIC_ACQUIRE)) { changes |= POLLERR; }
  poll_file_notify(socket->file, changes);
  if(socket->protocol->wake) { socket->protocol->wake(socket, events); }
}
int socket_queue_push(socket_endpoint_t* socket, const void* data, size_t length, const struct sockaddr_in* address) {
  if(length > SOCKET_MESSAGE_MAX) { return -EMSGSIZE; }
  if((length && !data) || !address) { return -EINVAL; }
  uint64_t flags = lock(&socket->queue_lock);
  if(socket->queue_count == SOCKET_QUEUE_DEPTH) { unlock(&socket->queue_lock, flags); return -ENOBUFS; }
  socket_message_t* message = &socket->queue[(socket->queue_head + socket->queue_count) % SOCKET_QUEUE_DEPTH];
  message->address = (struct sockaddr_in){.sin_family=AF_INET,.sin_port=address->sin_port,.sin_addr=address->sin_addr};
  message->length = length;
  if(length) { memcpy(message->data, data, length); }
  socket->queue_count++;
  unlock(&socket->queue_lock, flags);
  socket_notify(socket, SOCKET_EVENT_READ);
  return 0;
}
int64_t socket_queue_pop(socket_endpoint_t* socket, void* data, size_t size, int options, struct sockaddr_in* address) {
  if(options & ~MSG_PEEK) { return -EOPNOTSUPP; }
  uint64_t flags = lock(&socket->queue_lock);
  int64_t result = -EAGAIN;
  if(socket->queue_count) {
    socket_message_t* message = &socket->queue[socket->queue_head];
    result = -EMSGSIZE;
    if(size >= message->length) {
      if(message->length) { memcpy(data, message->data, message->length); }
      if(address) { *address = message->address; }
      result = message->length;
      if(!(options & MSG_PEEK)) {
        socket->queue_head = (socket->queue_head + 1) % SOCKET_QUEUE_DEPTH;
        socket->queue_count--;
      }
    }
  }
  unlock(&socket->queue_lock, flags);
  return result;
}
static int address_in(struct sockaddr_in* address, const void* pointer, size_t size) {
  if(size != sizeof(*address)) { return -EINVAL; }
  if(!user_buffer_in(address, pointer, sizeof(*address))) { return -EFAULT; }
  if(address->sin_family != AF_INET) { return -EAFNOSUPPORT; }
  memset(address->sin_zero, 0, sizeof(address->sin_zero));
  return 0;
}
// Validate both outputs before a receive, accept or SO_ERROR can consume state.
static int output_check(void* data, socklen_t* size_pointer, size_t maximum, socklen_t* size) {
  if(!user_buffer_in(size, size_pointer, sizeof(*size)) ||
     !user_buffer_valid(size_pointer, sizeof(*size), true)) { return -EFAULT; }
  if(*size > maximum) { *size = maximum; }
  return user_buffer_valid(data, *size, true) ? 0 : -EFAULT;
}
static int output_copy(void* data, socklen_t* size_pointer, const void* source, socklen_t size, socklen_t full) {
  if(!user_buffer_out(data, source, size) || !user_buffer_out(size_pointer, &full, sizeof(full))) { return -EFAULT; }
  return 0;
}
static int64_t socket_transfer(socket_endpoint_t* socket, void* data, size_t size, int options,
                                bool receive, struct sockaddr_in* address) {
  if(options & ~(MSG_DONTWAIT | (receive ? MSG_PEEK | MSG_TRUNC : MSG_NOSIGNAL))) { return -EOPNOTSUPP; }
  if(receive && socket->protocol->type == SOCK_STREAM && (options & MSG_TRUNC)) { return -EOPNOTSUPP; }
  if(receive ? !socket->protocol->receive : !socket->protocol->send) { return -EOPNOTSUPP; }
  uint64_t timeout = __atomic_load_n(receive ? &socket->receive_timeout : &socket->send_timeout, __ATOMIC_ACQUIRE);
  uint64_t now = ns_from_boot(), deadline = timeout ? now + timeout : 0;
  for(;;) {
    uint64_t generation = __atomic_load_n(&socket->generation, __ATOMIC_ACQUIRE);
    int64_t result = receive ? socket->protocol->receive(socket, data, size, options & (MSG_PEEK | MSG_TRUNC), address)
                            : socket->protocol->send(socket, data, size, address);
    if(result == -EPIPE && !receive && !(options & MSG_NOSIGNAL) && current) {
      proc_signal_enqueue(current, SIGPIPE);
    }
    if(result != -EAGAIN) { return result; }
    if((options & MSG_DONTWAIT) || (__atomic_load_n(&socket->status_flags, __ATOMIC_ACQUIRE) & O_NONBLOCK)) {
      return -EAGAIN;
    }
    if(proc_signal_has_unblocked(current)) { return -EINTR; }
    if(deadline && (uint64_t)ns_from_boot() >= deadline) { return -EAGAIN; }
    if(!socket->protocol->wait) { return -EOPNOTSUPP; }
    int rc = socket->protocol->wait(socket, receive ? SOCKET_EVENT_READ : SOCKET_EVENT_WRITE, generation, deadline);
    if(rc < 0) { return rc; }
  }
}
static int64_t socket_read(file_t* file, void* data, size_t size) {
  return socket_transfer(file->private_data, data, size, 0, true, NULL);
}
static int64_t socket_write(file_t* file, const void* data, size_t size) {
  return socket_transfer(file->private_data, (void*)data, size, 0, false, NULL);
}
static int64_t transfer(socket_endpoint_t* socket, syscall_frame_t* frame, bool receive) {
  void* user = (void*)frame->rsi;
  size_t size = frame->rdx;
  int options = frame->r10;
  if(options & ~(MSG_DONTWAIT | (receive ? MSG_PEEK | MSG_TRUNC : MSG_NOSIGNAL))) { return -EOPNOTSUPP; }
  size_t maximum = socket->protocol->type == SOCK_STREAM ? SOCKET_STREAM_MAX : SOCKET_MESSAGE_MAX;
  if(size > maximum) {
    if(!receive && socket->protocol->type != SOCK_STREAM) { return -EMSGSIZE; }
    size = maximum;
  }
  if(!user_buffer_valid(user, size, receive)) { return -EFAULT; }
  struct sockaddr_in address = {.sin_family=AF_INET};
  socklen_t address_size = 0;
  int rc;
  if(frame->r8) {
    rc = receive ? output_check((void*)frame->r8, (void*)frame->r9, sizeof(address), &address_size)
                 : address_in(&address, (void*)frame->r8, frame->r9);
    if(rc < 0) { return rc; }
  } else if(!receive && frame->r9) { return -EINVAL; }
  unsigned char* data = kmalloc(size ? size : 1);
  if(!data) { return -ENOMEM; }
  int64_t result;
  if(!receive && !user_buffer_in(data, user, size)) { result = -EFAULT; goto done; }
  result = socket_transfer(socket, data, size, options, receive, receive || frame->r8 ? &address : NULL);
  if(result > (int64_t)maximum || (result > (int64_t)size && !(receive && (options & MSG_TRUNC)))) {
    result = -EIO;
  }
  if(receive && result >= 0) {
    size_t copied = (size_t)result < size ? (size_t)result : size;
    memset(address.sin_zero, 0, sizeof(address.sin_zero));
    if(!user_buffer_out(user, data, copied)) { result = -EFAULT; }
    else if(frame->r8 && output_copy((void*)frame->r8, (void*)frame->r9, &address, address_size, sizeof(address))) {
      result = -EFAULT;
    }
  }
done:
  kfree(data);
  return result;
}
static int64_t message_transfer(socket_endpoint_t* socket, syscall_frame_t* frame, bool receive) {
  struct msghdr message;
  void* user = (void*)frame->rsi;
  int options = frame->rdx;
  if(options & ~(MSG_DONTWAIT | (receive ? MSG_PEEK | MSG_TRUNC : MSG_NOSIGNAL))) { return -EOPNOTSUPP; }
  if(!user_buffer_in(&message, user, sizeof(message)) ||
     (receive && !user_buffer_valid(user, sizeof(message), true))) { return -EFAULT; }
  if(message.msg_controllen) { return -EOPNOTSUPP; }
  if(message.msg_iovlen > IOV_MAX) { return -EMSGSIZE; }
  struct iovec vectors[IOV_MAX];
  if(!user_buffer_in(vectors, message.msg_iov, message.msg_iovlen * sizeof(*vectors))) { return -EFAULT; }
  size_t total = 0;
  for(size_t i = 0; i < message.msg_iovlen; i++) {
    if(vectors[i].iov_len > 65536 - total) { return -EMSGSIZE; }
    total += vectors[i].iov_len;
    if(!user_buffer_valid(vectors[i].iov_base, vectors[i].iov_len, receive)) { return -EFAULT; }
  }
  bool stream = socket->protocol->type == SOCK_STREAM;
  if(stream && receive && (options & MSG_TRUNC)) { return -EOPNOTSUPP; }
  size_t maximum = stream ? SOCKET_STREAM_MAX : SOCKET_MESSAGE_MAX;
  if(!receive && !stream && total > maximum) { return -EMSGSIZE; }
  size_t capacity = total < maximum ? total : maximum;
  struct sockaddr_in address = {.sin_family=AF_INET};
  socklen_t address_size = message.msg_namelen < sizeof(address) ? message.msg_namelen : sizeof(address);
  if(message.msg_name) {
    if(receive) {
      if(!user_buffer_valid(message.msg_name, address_size, true)) { return -EFAULT; }
    } else {
      int rc = address_in(&address, message.msg_name, message.msg_namelen);
      if(rc) { return rc; }
    }
  } else if(!receive && message.msg_namelen) { return -EINVAL; }
  uint8_t* data = kmalloc(capacity ? capacity : 1);
  if(!data) { return -ENOMEM; }
  int64_t result;
  if(!receive) {
    size_t offset = 0;
    for(size_t i = 0; i < message.msg_iovlen && offset < capacity; i++) {
      size_t part = vectors[i].iov_len < capacity - offset ? vectors[i].iov_len : capacity - offset;
      if(!user_buffer_in(data + offset, vectors[i].iov_base, part)) { result = -EFAULT; goto done; }
      offset += part;
    }
  }
  result = socket_transfer(socket, data, capacity, options | (receive && !stream ? MSG_TRUNC : 0), receive,
                            receive || message.msg_name ? &address : NULL);
  if(result > (int64_t)maximum || (!receive && result > (int64_t)capacity)) { result = -EIO; }
  if(receive && result >= 0) {
    size_t copied = (size_t)result < capacity ? (size_t)result : capacity, offset = 0;
    for(size_t i = 0; i < message.msg_iovlen && offset < copied; i++) {
      size_t part = vectors[i].iov_len < copied - offset ? vectors[i].iov_len : copied - offset;
      if(!user_buffer_out(vectors[i].iov_base, data + offset, part)) { result = -EFAULT; goto done; }
      offset += part;
    }
    if(message.msg_name) {
      memset(address.sin_zero, 0, sizeof(address.sin_zero));
      if(!user_buffer_out(message.msg_name, &address, address_size)) { result = -EFAULT; goto done; }
      message.msg_namelen = sizeof(address);
    } else { message.msg_namelen = 0; }
    message.msg_flags = (size_t)result > capacity ? MSG_TRUNC : 0;
    message.msg_controllen = 0;
    if(!user_buffer_out(user, &message, sizeof(message))) { result = -EFAULT; goto done; }
    if(!(options & MSG_TRUNC)) { result = copied; }
  }
done:
  kfree(data);
  return result;
}
static int option(socket_endpoint_t* socket, syscall_frame_t* frame, bool set) {
  if(frame->rsi != SOL_SOCKET) { return -ENOPROTOOPT; }
  unsigned option = frame->rdx;
  bool timeout = option == SO_RCVTIMEO || option == SO_SNDTIMEO;
  if(!timeout && option != SO_ERROR && option != SO_TYPE) {
    if(!socket->protocol->option) { return -ENOPROTOOPT; }
    int value = 0; socklen_t capacity;
    if(set) {
      if(frame->r8 != sizeof(value)) { return -EINVAL; }
      if(!user_buffer_in(&value, (void*)frame->r10, sizeof(value))) { return -EFAULT; }
      return socket->protocol->option(socket, option, true, &value);
    }
    int rc = output_check((void*)frame->r10, (void*)frame->r8, sizeof(value), &capacity);
    if(rc) { return rc; }
    rc = socket->protocol->option(socket, option, false, &value);
    return rc ? rc : output_copy((void*)frame->r10, (void*)frame->r8, &value, capacity, sizeof(value));
  }
  if(set && !timeout) { return -ENOPROTOOPT; }
  union { int value; struct timeval time; } data = {0};
  socklen_t size = timeout ? sizeof(data.time) : sizeof(data.value), capacity;
  uint64_t* time_pointer = option == SO_RCVTIMEO ? &socket->receive_timeout : &socket->send_timeout;
  if(set) {
    if(frame->r8 != size) { return -EINVAL; }
    if(!user_buffer_in(&data, (void*)frame->r10, size)) { return -EFAULT; }
    if(data.time.tv_sec < 0 || data.time.tv_sec > 86400 || data.time.tv_usec < 0 || data.time.tv_usec >= 1000000) {
      return -EINVAL;
    }
    __atomic_store_n(time_pointer, data.time.tv_sec * 1000000000ull + data.time.tv_usec * 1000ull, __ATOMIC_RELEASE);
    return 0;
  }
  int rc = output_check((void*)frame->r10, (void*)frame->r8, size, &capacity);
  if(rc < 0) { return rc; }
  if(timeout) {
    uint64_t ns = __atomic_load_n(time_pointer, __ATOMIC_ACQUIRE);
    data.time.tv_sec = ns / 1000000000ull; data.time.tv_usec = ns % 1000000000ull / 1000;
  } else {
    data.value = option == SO_TYPE ? socket->protocol->type : __atomic_load_n(&socket->error, __ATOMIC_ACQUIRE);
  }
  rc = output_copy((void*)frame->r10, (void*)frame->r8, &data, capacity, size);
  if(!rc && option == SO_ERROR && capacity == size) {
    int expected = data.value;
    __atomic_compare_exchange_n(&socket->error, &expected, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
  return rc;
}
static int socket_connect_wait(socket_endpoint_t* socket, const struct sockaddr_in* address) {
  if(!socket->protocol->connect) { return -EOPNOTSUPP; }
  int rc = socket->protocol->connect(socket, address);
  if(rc != -EINPROGRESS || (__atomic_load_n(&socket->status_flags, __ATOMIC_ACQUIRE) & O_NONBLOCK)) { return rc; }
  if(!socket->protocol->connect_status || !socket->protocol->wait) { return -EOPNOTSUPP; }
  uint64_t timeout = __atomic_load_n(&socket->send_timeout, __ATOMIC_ACQUIRE);
  uint64_t deadline = timeout ? (uint64_t)ns_from_boot() + timeout : 0;
  for(;;) {
    uint64_t generation = __atomic_load_n(&socket->generation, __ATOMIC_ACQUIRE);
    rc = socket->protocol->connect_status(socket);
    if(rc != -EINPROGRESS) { return rc; }
    if(proc_signal_has_unblocked(current)) { return -EINTR; }
    if(deadline && (uint64_t)ns_from_boot() >= deadline) { return -EINPROGRESS; }
    rc = socket->protocol->wait(socket, SOCKET_EVENT_WRITE, generation, deadline);
    if(rc) { return rc == -EAGAIN ? -EINPROGRESS : rc; }
  }
}
static int socket_accept_user(socket_endpoint_t* listener, void* address, socklen_t* length) {
  if(!listener->protocol->accept) { return -EOPNOTSUPP; }
  socklen_t capacity = 0;
  int rc = address ? output_check(address, length, sizeof(struct sockaddr_in), &capacity) : 0;
  if(rc) { return rc; }
  // Reserve all file/descriptor resources before removing a connection from the
  // accept queue. The file reference also survives interruptible waits.
  file_t* file;
  rc = socket_file_create(AF_INET, SOCK_STREAM, listener->protocol->protocol, &file);
  if(rc) { return rc; }
  int fd = proc_file_install(current, file, 0);
  if(fd < 0) { file_unref(file); return fd; }
  socket_endpoint_t* child = file->private_data;
  child->receive_timeout = __atomic_load_n(&listener->receive_timeout, __ATOMIC_ACQUIRE);
  child->send_timeout = __atomic_load_n(&listener->send_timeout, __ATOMIC_ACQUIRE);
  uint64_t deadline = child->receive_timeout ? (uint64_t)ns_from_boot() + child->receive_timeout : 0;
  for(;;) {
    uint64_t generation = __atomic_load_n(&listener->generation, __ATOMIC_ACQUIRE);
    rc = listener->protocol->accept(listener, child);
    if(rc != -EAGAIN) { break; }
    if(__atomic_load_n(&listener->status_flags, __ATOMIC_ACQUIRE) & O_NONBLOCK) { break; }
    if(proc_signal_has_unblocked(current)) { rc = -EINTR; break; }
    if(deadline && (uint64_t)ns_from_boot() >= deadline) { break; }
    if(!listener->protocol->wait) { rc = -EOPNOTSUPP; break; }
    rc = listener->protocol->wait(listener, SOCKET_EVENT_READ, generation, deadline);
    if(rc) { break; }
  }
  if(!rc && address) {
    struct sockaddr_in peer; socket_get_peer(child, &peer);
    rc = output_copy(address, length, &peer, capacity, sizeof(peer));
  }
  if(rc) { proc_file_close(current, fd); }
  file_unref(file); return rc ? rc : fd;
}
uint64_t socket_syscall(syscall_frame_t* frame) {
  if(!current) { return (frame->rax = -EINVAL); }
  int64_t result;
  file_t* file = NULL;
  if(frame->rax == SYS_SOCKET) {
    result = socket_file_create(frame->rdi, frame->rsi, frame->rdx, &file);
    if(!result) {
      result = proc_file_install(current, file, (frame->rsi & SOCK_CLOEXEC) ? FD_FLAG_CLOEXEC : 0);
      file_unref(file);
    }
    return (frame->rax = result);
  }
  file = proc_file_get(current, (int)frame->rdi, NULL);
  if(!file) { return (frame->rax = -EBADF); }
  if(unix_socket_file(file)) { result = unix_socket_call(file, frame); goto done; }
  if(!socket_file(file)) { result = -ENOTSOCK; goto done; }
  socket_endpoint_t* socket = file->private_data;
  struct sockaddr_in address;
  socklen_t size;
  switch(frame->rax) {
    case SYS_BIND:
    case SYS_CONNECT:
      if(frame->rax == SYS_CONNECT && socket->protocol->type == SOCK_DGRAM && frame->rdx >= sizeof(sa_family_t)) {
        sa_family_t family;
        if(!user_buffer_in(&family, (void*)frame->rsi, sizeof(family))) { result = -EFAULT; break; }
        if(family == AF_UNSPEC) {
          address = (struct sockaddr_in){.sin_family=AF_UNSPEC};
          result = socket->protocol->connect ? socket->protocol->connect(socket, &address) : -EOPNOTSUPP;
          break;
        }
      }
      result = address_in(&address, (void*)frame->rsi, frame->rdx);
      if(result) { break; }
      if(frame->rax == SYS_BIND) { result = socket_bind_endpoint(socket, &address); }
      else { result = socket_connect_wait(socket, &address); }
      break;
    case SYS_GETSOCKNAME:
    case SYS_GETPEERNAME: {
      result = output_check((void*)frame->rsi, (void*)frame->rdx, sizeof(address), &size);
      if(result) { break; }
      uint64_t flags = lock(&registry_lock);
      if(frame->rax == SYS_GETPEERNAME && !socket->connected) { result = -ENOTCONN; }
      address = frame->rax == SYS_GETSOCKNAME ? socket->local : socket->peer;
      unlock(&registry_lock, flags);
      if(!result && frame->rax == SYS_GETSOCKNAME && socket->protocol->name) {
        result = socket->protocol->name(socket, &address);
      }
      if(!result) { result = output_copy((void*)frame->rsi, (void*)frame->rdx, &address, size, sizeof(address)); }
      break;
    }
    case SYS_GETSOCKOPT: result = option(socket, frame, false); break;
    case SYS_SETSOCKOPT: result = option(socket, frame, true); break;
    case SYS_SENDMSG: result = message_transfer(socket, frame, false); break;
    case SYS_RECVMSG: result = message_transfer(socket, frame, true); break;
    case SYS_SENDTO: result = transfer(socket, frame, false); break;
    case SYS_RECVFROM: result = transfer(socket, frame, true); break;
    case SYS_LISTEN:
      result = (int)frame->rsi < 0 ? -EINVAL : socket->protocol->listen
        ? socket->protocol->listen(socket, frame->rsi) : -EOPNOTSUPP;
      break;
    case SYS_SOCKET_SHUTDOWN:
      result = frame->rsi > SHUT_RDWR ? -EINVAL : socket->protocol->shutdown
        ? socket->protocol->shutdown(socket, frame->rsi) : -EOPNOTSUPP;
      break;
    case SYS_ACCEPT:
      result = socket_accept_user(socket, (void*)frame->rsi, (void*)frame->rdx);
      break;
    default: result = -EOPNOTSUPP; break;
  }
done:
  file_unref(file);
  frame->rax = result;
  return frame->rax;
}
