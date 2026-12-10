#include "poll_internal.h"
#include <errno.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/tsc.h>
#include <kernel/user_buffer.h>
#include <sys/epoll.h>

#define EPOLL_LIMIT 64
#define EPOLL_SUPPORTED (EPOLLIN | EPOLLOUT | EPOLLPRI | EPOLLERR | EPOLLHUP | EPOLLRDHUP | EPOLLET)
_Static_assert(sizeof(struct epoll_event) == 12, "epoll event ABI");

struct epoll_instance;
struct interest {
  poll_subscription_t sub;
  struct epoll_instance* owner;
  struct interest *prev, *next;
  struct epoll_event event;
  uint64_t version;
  bool queued;
};
struct epoll_waiter {
  poll_waiter_t wait;
  struct epoll_waiter* next;
};
struct epoll_instance {
  struct interest interests[EPOLL_LIMIT];
  struct interest *head, *tail;
  unsigned ready;
  struct epoll_waiter* waiters;
};

static uint64_t ep_lock(void) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  return flags;
}
static void ep_unlock(uint64_t flags) {
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
}

static void enqueue_interest(void* context) {
  struct interest* item = context;
  struct epoll_instance* ep = item->owner;
  if(item->queued) { return; }
  item->prev = ep->tail;
  item->next = NULL;
  if(ep->tail) { ep->tail->next = item; }
  else { ep->head = item; }
  ep->tail = item;
  item->queued = true;
  ++ep->ready;
  for(struct epoll_waiter* w = ep->waiters; w; w = w->next) { poll_waiter_changed(&w->wait); }
}

static void dequeue_interest(struct interest* item) {
  if(!item->queued) { return; }
  struct epoll_instance* ep = item->owner;
  if(item->prev) { item->prev->next = item->next; }
  else { ep->head = item->next; }
  if(item->next) { item->next->prev = item->prev; }
  else { ep->tail = item->prev; }
  item->queued = false;
  --ep->ready;
}

// Called with poll_lock held, after detaching from the target's subscriber list.
static void forget_interest(poll_subscription_t* sub) {
  struct interest* item = sub->context;
  dequeue_interest(item);
  item->sub.file = NULL;
  ++item->version;
}

static int ep_close(file_t* file) {
  struct epoll_instance* ep = file->private_data;
  uint64_t flags = ep_lock();
  for(unsigned i = 0; i < EPOLL_LIMIT; ++i) {
    struct interest* item = &ep->interests[i];
    if(item->sub.file) { poll_unsubscribe_locked(&item->sub); }
  }
  ep_unlock(flags);
  kfree(ep);
  return 0;
}
static const file_ops_t ep_ops = { .close = ep_close };

static int ep_create(int flags) {
  if(flags & ~EPOLL_CLOEXEC) { return -EINVAL; }
  struct epoll_instance* ep = kcalloc(1, sizeof(*ep));
  if(!ep) { return -ENOMEM; }
  file_t* file = file_create(&ep_ops, ep, FILE_MODE_READ);
  if(!file) { kfree(ep); return -ENOMEM; }
  int fd = proc_file_install(current, file, flags ? FD_FLAG_CLOEXEC : 0);
  file_unref(file);
  return fd;
}

static int change_interest(struct epoll_instance* ep, file_t* file, int fd,
                           int op, const struct epoll_event* event) {
  struct interest* found = NULL;
  struct interest* vacant = NULL;
  for(unsigned i = 0; i < EPOLL_LIMIT; ++i) {
    struct interest* item = &ep->interests[i];
    if(item->sub.file == file && item->sub.fd == fd) { found = item; break; }
    if(!item->sub.file && !vacant) { vacant = item; }
  }
  if(op == EPOLL_CTL_ADD) {
    if(found) { return -EEXIST; }
    if(!vacant) { return -ENOSPC; }
    found = vacant;
    found->owner = ep;
    found->sub = (poll_subscription_t){.file=file, .fd=fd, .changed=enqueue_interest,
                                      .context=found, .final=forget_interest, .next=file->subscriptions};
    file->subscriptions = &found->sub;
  } else if(!found) { return -ENOENT; }
  if(op == EPOLL_CTL_DEL) {
    poll_unsubscribe_locked(&found->sub);
    forget_interest(&found->sub);
  } else {
    ++found->version;
    found->event = *event;
    found->sub.events = (short)event->events;
    enqueue_interest(found);
  }
  return 0;
}

static int ep_ctl(file_t* instance, int op, int fd, struct epoll_event* user) {
  if(op != EPOLL_CTL_ADD && op != EPOLL_CTL_MOD && op != EPOLL_CTL_DEL) { return -EINVAL; }
  struct epoll_event event = {0};
  if(op != EPOLL_CTL_DEL) {
    if(!user_buffer_in(&event, user, sizeof(event))) { return -EFAULT; }
    if(event.events & ~EPOLL_SUPPORTED) { return -EINVAL; }
  }
  file_t* file = proc_file_get(current, fd, NULL);
  if(!file) { return -EBADF; }
  int rc = -EINVAL;
  if(file->ops != &ep_ops) {
    uint64_t flags = ep_lock();
    rc = change_interest(instance->private_data, file, fd, op, &event);
    ep_unlock(flags);
  }
  file_unref(file);
  return rc;
}

// Final unref can already have committed to destruction while waiting for
// poll_lock. A weak interest must never resurrect that file.
static bool pin_live_file(file_t* file) {
  int64_t refs = __atomic_load_n(&file->refcount, __ATOMIC_RELAXED);
  while(refs > 0) {
    if(__atomic_compare_exchange_n(&file->refcount, &refs, refs + 1, false,
                                   __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { return true; }
  }
  return false;
}

static int collect_events(struct epoll_instance* ep, struct epoll_event* out, int capacity) {
  uint64_t flags = ep_lock();
  unsigned candidates = ep->ready;
  int count = 0;
  uint64_t seen = 0;
  while(candidates-- && ep->head && count < capacity) {
    struct interest* item = ep->head;
    uint64_t bit = 1ull << (item - ep->interests);
    if(seen & bit) { break; }
    seen |= bit;
    dequeue_interest(item);
    uint64_t version = item->version;
    file_t* file = item->sub.file;
    if(!pin_live_file(file)) { continue; }
    ep_unlock(flags);
    uint32_t ready = (uint16_t)poll_file(file);
    flags = ep_lock();
    if(item->version == version) {
      ready &= item->event.events | EPOLLERR | EPOLLHUP;
      if(ready) {
        out[count] = item->event;
        out[count++].events = ready;
        if(!(item->event.events & EPOLLET)) { enqueue_interest(item); }
      }
    }
    ep_unlock(flags);
    file_unref(file);
    flags = ep_lock();
  }
  ep_unlock(flags);
  return count;
}

static int ep_wait(file_t* instance, int fd, struct epoll_event* user, int maxevents, int ms) {
  if(maxevents <= 0) { return -EINVAL; }
  int limit = maxevents > EPOLL_LIMIT ? EPOLL_LIMIT : maxevents;
  if(!user_buffer_valid(user, limit * sizeof(*user), true)) { return -EFAULT; }
  struct epoll_event events[EPOLL_LIMIT];
  struct epoll_instance* ep = instance->private_data;
  struct epoll_waiter w = {.wait.proc = current};
  if(ms > 0) { w.wait.deadline = (uint64_t)ns_from_boot() + (uint64_t)ms * 1000000; }
  poll_subscription_t closed = {.file=instance, .group=proc_group(current), .fd=fd,
                                .changed=poll_waiter_changed, .context=&w.wait};
  poll_subscribe(&closed);
  uint64_t flags = ep_lock();
  w.next = ep->waiters;
  ep->waiters = &w;
  ep_unlock(flags);
  int rc;
  for(;;) {
    uint64_t generation = poll_sequence(&w.wait);
    file_t* live = proc_file_get(current, fd, NULL);
    bool same = live == instance;
    file_unref(live);
    if(!same) { rc = -EBADF; break; }
    rc = collect_events(ep, events, limit);
    if(rc || ms == 0 || (w.wait.deadline && (uint64_t)ns_from_boot() >= w.wait.deadline)) { break; }
    rc = poll_wait(&w.wait, generation);
    if(rc < 0) { break; }
  }
  flags = ep_lock();
  struct epoll_waiter** link = &ep->waiters;
  while(*link != &w) { link = &(*link)->next; }
  *link = w.next;
  ep_unlock(flags);
  poll_unsubscribe(&closed);
  if(rc > 0 && !user_buffer_out(user, events, rc * sizeof(*user))) { return -EFAULT; }
  return rc;
}

uint64_t epoll_syscall(syscall_frame_t* f) {
  if(f->rax == SYS_EPOLL_CREATE1) { return f->rax = ep_create(f->rdi); }
  file_t* file = proc_file_get(current, (int)f->rdi, NULL);
  if(!file) { return f->rax = -EBADF; }
  int rc = -EINVAL;
  if(file->ops == &ep_ops) {
    if(f->rax == SYS_EPOLL_CTL) { rc = ep_ctl(file, f->rsi, f->rdx, (void*)f->r10); }
    if(f->rax == SYS_EPOLL_WAIT) { rc = ep_wait(file, f->rdi, (void*)f->rsi, f->rdx, f->r10); }
  }
  file_unref(file);
  return f->rax = rc;
}
