#include <kernel/socket.h>
#include <kernel/condvar.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/heap.h>
#include <kernel/poll.h>
#include <kernel/signal.h>
#include <kernel/user_buffer.h>
#include <sys/un.h>
#include <errno.h>

#define UNIX_RIGHTS_MAX 16
#define FAMILY_SIZE offsetof(struct sockaddr_un, sun_path)

struct local_name {
  struct sockaddr_un addr;
  socklen_t len;
};

struct ancillary {
  struct ucred cred;
  bool credentials;
  unsigned count;
  file_t* rights[UNIX_RIGHTS_MAX];
};

struct packet {
  struct packet* next;
  struct local_name from;
  struct ancillary control;
  size_t start, length;
  char bytes[];
};

struct endpoint {
  struct endpoint* next_closed;
  file_t* file;
  int type, slot;
  bool bound, listening, connected, nonblock, passcred, read_closed, write_closed;
  struct local_name local, remote;
  dev_t cookie;
  struct endpoint* peer; // Weak, cleared under transport_lock on final close.
  struct ucred peercred;
  unsigned backlog, pending_count, count;
  file_t* pending[SOCKET_QUEUE_DEPTH]; // Listener owns unaccepted files.
  struct packet* head;
  struct packet* tail;
};

static kmutex_t transport_lock;
static kcondvar_t changed;
static struct endpoint* sockets[SOCKET_MAX_ENDPOINTS];
static struct endpoint* closed;
static bool draining_closed;
_Static_assert(SOCKET_MAX_ENDPOINTS <= 64, "Unix descriptor graph bitmap");
static dev_t next_cookie = 1;
static const file_ops_t stream_ops, dgram_ops;

static struct ucred credentials(void) {
  return (struct ucred){.pid=proc_group(current)->pid};
}

static void release_control(struct ancillary* c) {
  for(unsigned i = 0; i < c->count; ++i) { file_unref(c->rights[i]); }
  c->count = 0;
}

static void release_packets(struct packet* p) {
  while(p) {
    struct packet* next = p->next;
    release_control(&p->control);
    kfree(p);
    p = next;
  }
}

bool unix_socket_file(file_t* file) {
  return file && (file->ops == &stream_ops || file->ops == &dgram_ops);
}

static int allocate_locked(int type, bool nonblock, file_t** out) {
  unsigned slot = 0;
  while(slot < SOCKET_MAX_ENDPOINTS && sockets[slot]) { ++slot; }
  if(slot == SOCKET_MAX_ENDPOINTS) { return -ENFILE; }
  struct endpoint* s = kmalloc(sizeof(*s));
  if(!s) { return -ENOMEM; }
  *s = (struct endpoint){.type=type, .nonblock=nonblock, .slot=slot,
    .local={.addr.sun_family=AF_UNIX, .len=FAMILY_SIZE}};
  s->file = file_create(type == SOCK_STREAM ? &stream_ops : &dgram_ops, s, FILE_MODE_READ | FILE_MODE_WRITE);
  if(!s->file) { kfree(s); return -ENOMEM; }
  sockets[slot] = s;
  *out = s->file;
  return 0;
}

int unix_socket_create(int type, int protocol, file_t** out) {
  bool nonblock = type & SOCK_NONBLOCK;
  type &= ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
  if(type != SOCK_DGRAM && type != SOCK_STREAM) { return -ESOCKTNOSUPPORT; }
  if(protocol) { return -EPROTONOSUPPORT; }
  kmutex_lock(&transport_lock);
  int rc = allocate_locked(type, nonblock, out);
  kmutex_unlock(&transport_lock);
  return rc;
}

static short readiness(struct endpoint* s) {
  if(s->listening) { return s->pending_count ? POLLIN : 0; }
  short events = (s->head || s->read_closed) ? POLLIN : 0;
  if(s->type == SOCK_STREAM && s->connected) {
    if(!s->peer || s->peer->write_closed) { events |= POLLIN | POLLRDHUP; }
    if(!s->peer) { events |= POLLHUP; }
  }
  if(s->type == SOCK_DGRAM && s->connected && !s->peer) { events |= POLLERR; }
  if(s->peer && s->peer->read_closed) { events |= POLLERR; }
  if(!s->write_closed && ((s->type == SOCK_DGRAM && !s->connected) ||
     (s->peer && !s->peer->read_closed && s->peer->count < SOCKET_QUEUE_DEPTH))) { events |= POLLOUT; }
  return events;
}

static void notify(struct endpoint* s) {
  poll_file_notify(s->file, readiness(s));
}

static void notify_writers(struct endpoint* receiver) {
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; ++i) {
    if(sockets[i] && sockets[i]->peer == receiver) { notify(sockets[i]); }
  }
  kcondvar_broadcast(&changed);
}

static short unix_poll(file_t* file) {
  kmutex_lock(&transport_lock);
  short events = readiness(file->private_data);
  kmutex_unlock(&transport_lock);
  return events;
}

static int unix_close(file_t* file) {
  struct endpoint* s = file->private_data;
  kmutex_lock(&transport_lock);
  sockets[s->slot] = NULL;
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; ++i) {
    if(sockets[i] && sockets[i]->peer == s) {
      sockets[i]->peer = NULL;
      notify(sockets[i]);
    }
  }
  kcondvar_broadcast(&changed);
  // Releasing an in-flight descriptor may close another Unix socket. Drain
  // iteratively so descriptor chains do not consume the task's kernel stack.
  s->next_closed = closed;
  closed = s;
  if(!draining_closed) {
    draining_closed = true;
    while(closed) {
      s = closed;
      closed = s->next_closed;
      kmutex_unlock(&transport_lock);
      release_packets(s->head);
      for(unsigned i = 0; i < s->pending_count; ++i) { file_unref(s->pending[i]); }
      kfree(s);
      kmutex_lock(&transport_lock);
    }
    draining_closed = false;
  }
  kmutex_unlock(&transport_lock);
  return 0;
}

int unix_socket_flags(file_t* file, int command, unsigned flags) {
  struct endpoint* s = file->private_data;
  kmutex_lock(&transport_lock);
  int rc = -EINVAL;
  if(command == F_GETFL) { rc = O_RDWR | (s->nonblock ? O_NONBLOCK : 0); }
  if(command == F_SETFL && !(flags & ~(O_ACCMODE | O_NONBLOCK))) {
    s->nonblock = flags & O_NONBLOCK;
    kcondvar_broadcast(&changed);
    rc = 0;
  }
  kmutex_unlock(&transport_lock);
  return rc;
}

static int address_in(struct local_name* name, const void* user, size_t length) {
  if(length <= FAMILY_SIZE || length > sizeof(name->addr)) { return -EINVAL; }
  *name = (struct local_name){.len=length};
  if(!user_buffer_in(&name->addr, user, length)) { return -EFAULT; }
  if(name->addr.sun_family != AF_UNIX) { return -EAFNOSUPPORT; }
  if(name->addr.sun_path[0]) {
    size_t n = strnlen(name->addr.sun_path, length - FAMILY_SIZE);
    if(n == sizeof(name->addr.sun_path)) { return -ENAMETOOLONG; }
    name->len = FAMILY_SIZE + n + 1;
  }
  return 0;
}

static bool same_name(const struct local_name* a, const struct local_name* b) {
  return a->len == b->len && !memcmp(&a->addr, &b->addr, a->len);
}

// tmpfs stores the bind generation on the socket inode. Looking it up on
// each addressed call honors unlink, rename, symlinks and pathname reuse.
static int resolve(const struct local_name* name, struct endpoint** dest) {
  dev_t cookie = 0;
  if(name->addr.sun_path[0]) {
    char absolute[VFS_PATH_MAX];
    int rc = vfs_walk_path(proc_group(current)->cwd, name->addr.sun_path, absolute, sizeof(absolute), true);
    if(rc < 0) { return rc; }
    fs_path_info_t info;
    if(!vfs_path_info(absolute, &info)) { return -ENOENT; }
    if(!S_ISSOCK(info.mode)) { return -ECONNREFUSED; }
    if(!(info.mode & S_IWUSR)) { return -EACCES; }
    cookie = info.rdev;
    if(!cookie) { return -ECONNREFUSED; }
  }
  for(unsigned i = 0; i < SOCKET_MAX_ENDPOINTS; ++i) {
    struct endpoint* s = sockets[i];
    if(s && s->bound && (cookie ? cookie == s->cookie : same_name(name, &s->local))) {
      *dest = s;
      return 0;
    }
  }
  return -ECONNREFUSED;
}

static int bind_locked(struct endpoint* s, const struct local_name* name) {
  if(s->bound || s->connected) { return -EINVAL; }
  if(name->addr.sun_path[0]) {
    char absolute[VFS_PATH_MAX];
    int rc = vfs_walk_path(proc_group(current)->cwd, name->addr.sun_path, absolute, sizeof(absolute), false);
    if(rc < 0) { return rc; }
    if(!next_cookie) { return -ENOSPC; }
    rc = vfs_mknod(absolute, S_IFSOCK | 0755, next_cookie);
    if(rc < 0) { return rc == -EEXIST ? -EADDRINUSE : rc; }
    s->cookie = next_cookie++;
  } else {
    struct endpoint* existing;
    if(resolve(name, &existing) == 0) { return -EADDRINUSE; }
  }
  s->local = *name;
  s->bound = true;
  return 0;
}

static int connect_locked(struct endpoint* s, const struct local_name* name) {
  if(s->listening || (s->type == SOCK_STREAM && s->connected)) { return -EISCONN; }
  struct endpoint* peer;
  int rc = resolve(name, &peer);
  if(rc < 0) { return rc; }
  if(peer->type != s->type) { return -EPROTOTYPE; }
  if(s->type == SOCK_STREAM) {
    if(!peer->listening) { return -ECONNREFUSED; }
    if(peer->pending_count >= peer->backlog) { return -EAGAIN; }
    file_t* child_file;
    rc = allocate_locked(SOCK_STREAM, false, &child_file);
    if(rc < 0) { return rc; }
    struct endpoint* child = child_file->private_data;
    child->local = peer->local;
    child->remote = s->local;
    child->peer = s;
    child->peercred = credentials();
    s->peercred = peer->peercred;
    child->passcred = peer->passcred;
    child->connected = true;
    peer->pending[peer->pending_count++] = child_file;
    notify(peer);
    peer = child;
  }
  s->peer = peer;
  s->remote = peer->local;
  s->connected = true;
  notify(s);
  kcondvar_broadcast(&changed);
  return 0;
}

static int wait_locked(struct endpoint* s, int flags) {
  if(s->nonblock || (flags & MSG_DONTWAIT)) { return -EAGAIN; }
  if(proc_cancel_requested(current) || proc_signal_has_unblocked(current)) { return -EINTR; }
  kcondvar_wait(&changed, &transport_lock);
  return (proc_cancel_requested(current) || proc_signal_has_unblocked(current)) ? -EINTR : 0;
}

// A queued file reference or pending accept owns the destination file.
// Reject only edges that would make that ownership graph cyclic.
static bool reaches(struct endpoint* start, struct endpoint* target) {
  uint64_t seen = 0, todo = UINT64_C(1) << start->slot;
  while(todo) {
    unsigned slot = __builtin_ctzll(todo);
    uint64_t bit = UINT64_C(1) << slot;
    todo &= ~bit;
    seen |= bit;
    struct endpoint* s = sockets[slot];
    if(s == target) { return true; }
    for(unsigned i = 0; i < s->pending_count; ++i) {
      struct endpoint* child = s->pending[i]->private_data;
      todo |= UINT64_C(1) << child->slot;
    }
    for(struct packet* p = s->head; p; p = p->next) {
      for(unsigned i = 0; i < p->control.count; ++i) {
        if(unix_socket_file(p->control.rights[i])) {
          struct endpoint* next = p->control.rights[i]->private_data;
          todo |= UINT64_C(1) << next->slot;
        }
      }
    }
    todo &= ~seen;
  }
  return false;
}

static int64_t transmit(struct endpoint* s, const void* bytes, size_t n, int flags,
                        const struct local_name* to, struct ancillary* control) {
  if(s->type == SOCK_STREAM && n > SOCKET_STREAM_MAX) { n = SOCKET_STREAM_MAX; }
  kmutex_lock(&transport_lock);
  int64_t rc;
  for(;;) {
    struct endpoint* dest = s->peer;
    if(to) {
      if(s->type == SOCK_STREAM) { rc = -EISCONN; break; }
      rc = resolve(to, &dest);
      if(rc < 0) { break; }
    }
    if(!dest || s->write_closed || dest->read_closed) {
      if(!dest && !s->connected) { rc = s->type == SOCK_STREAM ? -ENOTCONN : -EDESTADDRREQ; }
      else if(!dest && s->type == SOCK_DGRAM) { rc = -ECONNREFUSED; }
      else { rc = -EPIPE; }
      break;
    }
    if(!n && s->type == SOCK_STREAM) { rc = control->count || control->credentials ? -EINVAL : 0; break; }
    if(dest->type != s->type) { rc = -EPROTOTYPE; break; }
    if(dest->type == SOCK_DGRAM && dest->connected && dest->peer != s) { rc = -EPERM; break; }
    if(dest->count == SOCKET_QUEUE_DEPTH) {
      rc = wait_locked(s, flags);
      if(rc < 0) { break; }
      continue;
    }
    rc = 0;
    for(unsigned i = 0; i < control->count; ++i) {
      file_t* f = control->rights[i];
      if(unix_socket_file(f) && reaches(f->private_data, dest)) { rc = -ELOOP; break; }
    }
    if(rc < 0) { break; }
    struct packet* p = kmalloc(sizeof(*p) + n);
    if(!p) { rc = -ENOMEM; break; }
    *p = (struct packet){.length=n, .from=s->local, .control=*control};
    control->count = 0;
    p->control.credentials |= dest->passcred;
    p->control.cred = credentials();
    if(n) { memcpy(p->bytes, bytes, n); }
    if(dest->tail) { dest->tail->next = p; } else { dest->head = p; }
    dest->tail = p;
    ++dest->count;
    notify(dest);
    kcondvar_broadcast(&changed);
    rc = n;
    break;
  }
  kmutex_unlock(&transport_lock);
  if(rc == -EPIPE && s->type == SOCK_STREAM && !(flags & MSG_NOSIGNAL)) { proc_signal_enqueue(current, SIGPIPE); }
  return rc;
}

static int64_t receive(struct endpoint* s, void* bytes, size_t n, int flags,
                       struct local_name* from, struct ancillary* control, int* output_flags) {
  kmutex_lock(&transport_lock);
  int64_t rc;
  if(s->type == SOCK_STREAM && !s->connected) { rc = -ENOTCONN; goto done; }
  if(s->type == SOCK_STREAM && !n) { rc = 0; goto done; }
  while(!s->head) {
    if(s->read_closed || (s->type == SOCK_STREAM && (!s->peer || s->peer->write_closed))) { rc = 0; goto done; }
    rc = wait_locked(s, flags);
    if(rc < 0) { goto done; }
  }
  struct packet* p = s->head;
  size_t copied = n < p->length ? n : p->length;
  if(copied) { memcpy(bytes, p->bytes + p->start, copied); }
  *from = p->from;
  *control = p->control;
  bool datagram = s->type == SOCK_DGRAM;
  if(datagram && copied < p->length) { *output_flags |= MSG_TRUNC; }
  rc = datagram && (flags & MSG_TRUNC) ? p->length : copied;
  if(flags & MSG_PEEK) {
    for(unsigned i = 0; i < control->count; ++i) { file_ref(control->rights[i]); }
  } else {
    p->control = (struct ancillary){0};
    p->start += copied;
    p->length -= copied;
    if(datagram || !p->length) {
      s->head = p->next;
      if(!s->head) { s->tail = NULL; }
      --s->count;
      kfree(p);
      notify_writers(s);
    }
  }
done:
  kmutex_unlock(&transport_lock);
  return rc;
}

static int64_t unix_read(file_t* file, void* data, size_t size) {
  struct ancillary control = {0};
  struct local_name from;
  int flags = 0;
  int64_t rc = receive(file->private_data, data, size, 0, &from, &control, &flags);
  release_control(&control);
  return rc;
}

static int64_t unix_write(file_t* file, const void* data, size_t size) {
  struct ancillary control = {0};
  return transmit(file->private_data, data, size, 0, NULL, &control);
}

static int unix_stat(file_t* file, struct stat* st) {
  (void)file;
  *st = (struct stat){.st_mode=S_IFSOCK | 0600, .st_nlink=1};
  return 0;
}

static const file_ops_t stream_ops = {.close=unix_close, .poll=unix_poll, .stat=unix_stat,
  .read=unix_read, .write=unix_write, .stream_max=SOCKET_STREAM_MAX};
static const file_ops_t dgram_ops = {.close=unix_close, .poll=unix_poll, .stat=unix_stat,
  .read=unix_read, .write=unix_write, .packet_max=SOCKET_MESSAGE_MAX, .packet_empty=true};

#define CONTROL_CAPACITY (CMSG_SPACE(UNIX_RIGHTS_MAX * sizeof(int)) + CMSG_SPACE(sizeof(struct ucred)))
union control_buffer {
  struct cmsghdr alignment;
  unsigned char bytes[CONTROL_CAPACITY];
};

static int import_control(const struct msghdr* msg, struct ancillary* out) {
  union control_buffer buf;
  if(msg->msg_controllen > sizeof(buf)) { return -EMSGSIZE; }
  if(!user_buffer_in(buf.bytes, msg->msg_control, msg->msg_controllen)) { return -EFAULT; }
  size_t pos = 0;
  while(pos < msg->msg_controllen) {
    size_t left = msg->msg_controllen - pos;
    struct cmsghdr* c = (void*)(buf.bytes + pos);
    if(left < sizeof(*c) || c->cmsg_len < CMSG_LEN(0) || c->cmsg_len > left ||
       c->cmsg_level != SOL_SOCKET) { return -EINVAL; }
    size_t bytes = c->cmsg_len - CMSG_LEN(0);
    if(c->cmsg_type == SCM_RIGHTS) {
      unsigned n = bytes / sizeof(int);
      if(!n || bytes % sizeof(int) || n > UNIX_RIGHTS_MAX - out->count) { return -EINVAL; }
      for(unsigned i = 0; i < n; ++i) {
        int fd;
        memcpy(&fd, CMSG_DATA(c) + i * sizeof(fd), sizeof(fd));
        file_t* file = proc_file_get(current, fd, NULL);
        if(!file) { return -EBADF; }
        out->rights[out->count++] = file;
      }
    } else if(c->cmsg_type == SCM_CREDENTIALS) {
      struct ucred supplied, actual = credentials();
      if(bytes != sizeof(supplied)) { return -EINVAL; }
      memcpy(&supplied, CMSG_DATA(c), bytes);
      if(supplied.pid != actual.pid || supplied.uid != actual.uid || supplied.gid != actual.gid) { return -EPERM; }
      out->credentials = true;
    } else { return -EINVAL; }
    pos += CMSG_ALIGN(c->cmsg_len);
  }
  return 0;
}

struct delivered {
  int fds[UNIX_RIGHTS_MAX];
  unsigned count;
};

static int export_control(struct msghdr* msg, struct ancillary* c, int flags, struct delivered* installed) {
  union control_buffer buf = {0};
  size_t room = msg->msg_controllen < sizeof(buf) ? msg->msg_controllen : sizeof(buf);
  size_t used = 0;
  if(c->credentials) {
    if(room >= CMSG_LEN(sizeof(c->cred))) {
      struct cmsghdr* h = (void*)buf.bytes;
      *h = (struct cmsghdr){CMSG_LEN(sizeof(c->cred)), SOL_SOCKET, SCM_CREDENTIALS};
      memcpy(CMSG_DATA(h), &c->cred, sizeof(c->cred));
      used = CMSG_SPACE(sizeof(c->cred));
      if(used > room) { used = room; }
    } else { msg->msg_flags |= MSG_CTRUNC; }
  }
  for(unsigned i = 0; i < c->count; ++i) {
    if(CMSG_LEN((i + 1) * sizeof(int)) > room - used) { break; }
    int fd = proc_file_install(current, c->rights[i], (flags & MSG_CMSG_CLOEXEC) ? FD_FLAG_CLOEXEC : 0);
    if(fd < 0) { break; }
    installed->fds[installed->count++] = fd;
  }
  if(installed->count < c->count) { msg->msg_flags |= MSG_CTRUNC; }
  if(installed->count) {
    size_t size = installed->count * sizeof(int);
    struct cmsghdr* h = (void*)(buf.bytes + used);
    *h = (struct cmsghdr){CMSG_LEN(size), SOL_SOCKET, SCM_RIGHTS};
    memcpy(CMSG_DATA(h), installed->fds, size);
    used += CMSG_SPACE(size);
    if(used > room) { used = room; }
  }
  msg->msg_controllen = used;
  return user_buffer_out(msg->msg_control, buf.bytes, used) ? 0 : -EFAULT;
}

static int copy_name(void* addr, socklen_t capacity, const struct local_name* name) {
  size_t n = capacity < name->len ? capacity : name->len;
  return user_buffer_out(addr, &name->addr, n) ? 0 : -EFAULT;
}

static int output_address(void* addr, socklen_t* length, socklen_t* cap) {
  if(!addr) { *cap = 0; return 0; }
  if(!user_buffer_in(cap, length, sizeof(*cap)) || !user_buffer_valid(length, sizeof(*cap), true)) { return -EFAULT; }
  if(*cap > sizeof(struct sockaddr_un)) { *cap = sizeof(struct sockaddr_un); }
  return user_buffer_valid(addr, *cap, true) ? 0 : -EFAULT;
}

static int64_t transfer_call(struct endpoint* s, syscall_frame_t* f) {
  bool recv = f->rax == SYS_RECVFROM || f->rax == SYS_RECVMSG;
  bool vector = f->rax == SYS_SENDMSG || f->rax == SYS_RECVMSG;
  int flags = vector ? f->rdx : f->r10;
  if(flags & ~(MSG_DONTWAIT | (recv ? MSG_PEEK | MSG_TRUNC | MSG_CMSG_CLOEXEC : MSG_NOSIGNAL))) { return -EOPNOTSUPP; }
  struct msghdr msg = {0};
  struct iovec iov[IOV_MAX];
  if(vector) {
    if(!user_buffer_in(&msg, (void*)f->rsi, sizeof(msg)) ||
       (recv && !user_buffer_valid((void*)f->rsi, sizeof(msg), true))) { return -EFAULT; }
    if(msg.msg_iovlen > IOV_MAX) { return -EMSGSIZE; }
    if(!user_buffer_in(iov, msg.msg_iov, msg.msg_iovlen * sizeof(*iov))) { return -EFAULT; }
  } else {
    msg.msg_iovlen = 1;
    iov[0] = (struct iovec){(void*)f->rsi, f->rdx};
    msg.msg_name = (void*)f->r8;
    if(recv) {
      int rc = output_address(msg.msg_name, (void*)f->r9, &msg.msg_namelen);
      if(rc < 0) { return rc; }
    } else { msg.msg_namelen = f->r9; }
  }
  struct local_name name = {0};
  if(msg.msg_name) {
    if(!recv) {
      int rc = address_in(&name, msg.msg_name, msg.msg_namelen);
      if(rc < 0) { return rc; }
    } else {
      if(msg.msg_namelen > sizeof(name.addr)) { msg.msg_namelen = sizeof(name.addr); }
      if(!user_buffer_valid(msg.msg_name, msg.msg_namelen, true)) { return -EFAULT; }
    }
  }
  if(recv && !user_buffer_valid(msg.msg_control, msg.msg_controllen < CONTROL_CAPACITY ?
                                msg.msg_controllen : CONTROL_CAPACITY, true)) { return -EFAULT; }
  size_t limit = s->type == SOCK_STREAM ? SOCKET_STREAM_MAX : SOCKET_MESSAGE_MAX;
  size_t total = 0;
  for(unsigned i = 0; i < msg.msg_iovlen; ++i) {
    if(iov[i].iov_len > limit - total) {
      if(!recv && s->type == SOCK_DGRAM) { return -EMSGSIZE; }
      iov[i].iov_len = limit - total;
    }
    if(!user_buffer_valid(iov[i].iov_base, iov[i].iov_len, recv)) { return -EFAULT; }
    total += iov[i].iov_len;
  }
  char* bytes = kmalloc(total ? total : 1);
  if(!bytes) { return -ENOMEM; }
  struct ancillary control = {0};
  struct delivered installed = {0};
  msg.msg_flags = 0;
  int64_t rc;
  if(recv) {
    rc = receive(s, bytes, total, flags, &name, &control, &msg.msg_flags);
    if(rc < 0) { goto done; }
    size_t copied = 0;
    for(unsigned i = 0; i < msg.msg_iovlen && copied < (size_t)rc; ++i) {
      size_t n = iov[i].iov_len < (size_t)rc - copied ? iov[i].iov_len : (size_t)rc - copied;
      if(!user_buffer_out(iov[i].iov_base, bytes + copied, n)) { rc = -EFAULT; goto done; }
      copied += n;
    }
    if(msg.msg_name) {
      if(copy_name(msg.msg_name, msg.msg_namelen, &name) < 0 ||
         (!vector && !user_buffer_out((void*)f->r9, &name.len, sizeof(name.len)))) { rc = -EFAULT; goto done; }
    }
    msg.msg_namelen = msg.msg_name ? name.len : 0;
    if(vector && (export_control(&msg, &control, flags, &installed) < 0 ||
                  !user_buffer_out((void*)f->rsi, &msg, sizeof(msg)))) { rc = -EFAULT; }
  } else {
    rc = import_control(&msg, &control);
    if(rc < 0) { goto done; }
    size_t pos = 0;
    for(unsigned i = 0; i < msg.msg_iovlen; ++i) {
      if(!user_buffer_in(bytes + pos, iov[i].iov_base, iov[i].iov_len)) { rc = -EFAULT; goto done; }
      pos += iov[i].iov_len;
    }
    rc = transmit(s, bytes, total, flags, msg.msg_name ? &name : NULL, &control);
  }
done:
  if(rc < 0) {
    for(unsigned i = 0; i < installed.count; ++i) { proc_file_close(current, installed.fds[i]); }
  }
  release_control(&control);
  kfree(bytes);
  return rc;
}

static int accept_locked(struct endpoint* s, void* addr, socklen_t* length, file_t** drop) {
  if(!s->listening) { return -EINVAL; }
  socklen_t cap;
  int rc = output_address(addr, length, &cap);
  if(rc < 0) { return rc; }
  while(!s->pending_count) {
    rc = wait_locked(s, 0);
    if(rc < 0) { return rc; }
  }
  file_t* file = s->pending[0];
  struct endpoint* child = file->private_data;
  if(addr && (copy_name(addr, cap, &child->remote) < 0 ||
     !user_buffer_out(length, &child->remote.len, sizeof(*length)))) { return -EFAULT; }
  rc = proc_file_install(current, file, 0);
  if(rc >= 0) {
    --s->pending_count;
    memmove(s->pending, s->pending + 1, s->pending_count * sizeof(file));
    *drop = file;
    kcondvar_broadcast(&changed);
  }
  return rc;
}

static int option_locked(struct endpoint* s, syscall_frame_t* f) {
  if(f->rsi != SOL_SOCKET) { return -ENOPROTOOPT; }
  int value;
  if(f->rax == SYS_SETSOCKOPT) {
    if(f->rdx != SO_PASSCRED) { return -ENOPROTOOPT; }
    if(f->r8 != sizeof(value)) { return -EINVAL; }
    if(!user_buffer_in(&value, (void*)f->r10, sizeof(value))) { return -EFAULT; }
    s->passcred = value != 0;
    return 0;
  }
  const void* data = &value;
  socklen_t size = sizeof(value), cap;
  switch(f->rdx) {
    case SO_PEERCRED:
      if(!s->connected || s->type != SOCK_STREAM) { return -ENOTCONN; }
      data = &s->peercred;
      size = sizeof(s->peercred);
      break;
    case SO_PASSCRED: value = s->passcred; break;
    case SO_ACCEPTCONN: value = s->listening; break;
    case SO_TYPE: value = s->type; break;
    case SO_ERROR: value = 0; break;
    default: return -ENOPROTOOPT;
  }
  if(!user_buffer_in(&cap, (void*)f->r8, sizeof(cap))) { return -EFAULT; }
  if(size > cap) { size = cap; }
  return user_buffer_out((void*)f->r10, data, size) && user_buffer_out((void*)f->r8, &size, sizeof(size)) ? 0 : -EFAULT;
}

int64_t unix_socket_call(file_t* file, syscall_frame_t* f) {
  struct endpoint* s = file->private_data;
  if(f->rax == SYS_SENDTO || f->rax == SYS_RECVFROM || f->rax == SYS_SENDMSG || f->rax == SYS_RECVMSG) {
    return transfer_call(s, f);
  }
  int rc = -EOPNOTSUPP;
  struct local_name name;
  file_t* drop = NULL;
  struct packet* discard = NULL;
  kmutex_lock(&transport_lock);
  switch(f->rax) {
    case SYS_BIND:
    case SYS_CONNECT:
      if(f->rax == SYS_CONNECT && s->type == SOCK_DGRAM && f->rdx >= sizeof(sa_family_t)) {
        sa_family_t family;
        if(!user_buffer_in(&family, (void*)f->rsi, sizeof(family))) { rc = -EFAULT; break; }
        if(family == AF_UNSPEC) {
          s->peer = NULL;
          s->connected = false;
          notify(s);
          kcondvar_broadcast(&changed);
          rc = 0;
          break;
        }
      }
      rc = address_in(&name, (void*)f->rsi, f->rdx);
      if(!rc) {
        if(f->rax == SYS_BIND) { rc = bind_locked(s, &name); }
        else {
          do {
            rc = connect_locked(s, &name);
            if(rc != -EAGAIN) { break; }
            rc = wait_locked(s, 0);
          } while(!rc);
        }
      }
      break;
    case SYS_LISTEN:
      if(s->type != SOCK_STREAM) { break; }
      if(!s->bound || s->connected || (int)f->rsi < 0) { rc = -EINVAL; break; }
      s->listening = true;
      s->peercred = credentials();
      s->backlog = f->rsi > SOCKET_QUEUE_DEPTH ? SOCKET_QUEUE_DEPTH : f->rsi;
      if(!s->backlog) { s->backlog = 1; }
      kcondvar_broadcast(&changed);
      rc = 0;
      break;
    case SYS_ACCEPT: rc = accept_locked(s, (void*)f->rsi, (void*)f->rdx, &drop); break;
    case SYS_GETSOCKNAME:
    case SYS_GETPEERNAME: {
      if(f->rax == SYS_GETPEERNAME && !s->connected) { rc = -ENOTCONN; break; }
      name = f->rax == SYS_GETSOCKNAME ? s->local : s->remote;
      socklen_t cap;
      rc = output_address((void*)f->rsi, (void*)f->rdx, &cap);
      if(!rc && (!f->rsi || copy_name((void*)f->rsi, cap, &name) < 0 ||
         !user_buffer_out((void*)f->rdx, &name.len, sizeof(name.len)))) { rc = -EFAULT; }
      break;
    }
    case SYS_SETSOCKOPT:
    case SYS_GETSOCKOPT: rc = option_locked(s, f); break;
    case SYS_SOCKET_SHUTDOWN:
      if(!s->connected) { rc = -ENOTCONN; break; }
      if(f->rsi > SHUT_RDWR) { rc = -EINVAL; break; }
      if(f->rsi != SHUT_RD) { s->write_closed = true; }
      if(f->rsi != SHUT_WR) {
        s->read_closed = true;
        discard = s->head;
        s->head = s->tail = NULL;
        s->count = 0;
      }
      notify(s);
      notify_writers(s);
      rc = 0;
      break;
  }
  kmutex_unlock(&transport_lock);
  if(drop) { file_unref(drop); }
  release_packets(discard);
  return rc;
}
