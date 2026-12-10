#include <kernel/poll.h>
#include <kernel/spinlock.h>
#include <kernel/file.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/proc.h>
#include <kernel/signal.h>
#include <kernel/tsc.h>
#include <kernel/user_buffer.h>
#include <errno.h>

_Static_assert(sizeof(struct pollfd) == 8, "poll descriptor ABI");
typedef struct poll_waiter {
  struct poll_waiter* next;
  proc_info_p proc;
  uint64_t deadline;
  uint64_t generation;
  bool parked, done;
  int result;
} poll_waiter_t;
static spinlock_t poll_lock;
static poll_waiter_t* poll_waiters;


static void poll_complete(poll_waiter_t* w, int result) {
  w->result=result; w->done=true;
  if(w->proc == current) { w->proc->state=PROC_STATE_RUNNING; }
  else { proc_mark_ready(w->proc); }
}
void poll_subscribe(poll_subscription_t* s) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  s->next = s->file->subscriptions;
  s->file->subscriptions = s;
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
}

void poll_unsubscribe(poll_subscription_t* s) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  poll_subscription_t** link = &s->file->subscriptions;
  while(*link && *link != s) { link = &(*link)->next; }
  if(*link) { *link = s->next; }
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
}

static void notify_subscribers(file_t* file, short events, proc_info_p group, int fd) {
  if(!file) { return; }
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  for(poll_subscription_t* s = file->subscriptions; s; s = s->next) {
    if(group && (s->group != group || s->fd != fd)) { continue; }
    if(events & (s->events | POLLERR | POLLHUP | POLLNVAL)) { s->changed(s->context); }
  }
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
}

void poll_file_notify(file_t* file, short events) {
  if(events & POLLIN) { events |= POLLRDNORM; }
  if(events & POLLOUT) { events |= POLLWRNORM; }
  notify_subscribers(file, events, NULL, -1);
}
void poll_fd_closed(proc_info_p group, int fd, file_t* file) {
  notify_subscribers(file, POLLNVAL, group, fd);
}

static void changed(void* context) {
  poll_waiter_t* w = context;
  ++w->generation;
  if(w->parked && !w->done) { poll_complete(w,0); }
}
// Timer interrupt, before the scheduler may switch stacks. Independent of NICs.
void poll_tick(void) {
  uint64_t flags=interrupts_save_disable(); spinlock_lock(&poll_lock);
  uint64_t now=ns_from_boot();
  for(poll_waiter_t* w=poll_waiters; w; w=w->next) {
    if(w->done) { continue; }
    if(proc_signal_has_unblocked(w->proc)) { poll_complete(w,-EINTR); }
    else if(w->deadline && now >= w->deadline) { poll_complete(w,0); }
  }
  spinlock_unlock(&poll_lock); interrupts_restore(flags);
}
static uint64_t poll_sequence(poll_waiter_t* w) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  uint64_t gen = w->generation;
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
  return gen;
}

static int poll_wait(poll_waiter_t* w, uint64_t generation) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  int rc = 0;
  if(proc_signal_has_unblocked(current)) { rc = -EINTR; goto unlock; }
  if(w->generation != generation || (w->deadline && (uint64_t)ns_from_boot() >= w->deadline)) { goto unlock; }
  w->parked = true;
  w->done = false;
  w->next = poll_waiters;
  poll_waiters = w;
  while(!w->done) {
    current->state = PROC_STATE_WAITING;
    proc_request_yield();
    spinlock_unlock(&poll_lock);
#ifdef MENIOS_HOST_TEST
    extern void poll_test_cycle(void);
    poll_test_cycle();
#else
    __asm__ volatile("sti; hlt; cli" ::: "memory");
#endif
    spinlock_lock(&poll_lock);
    if(!w->done && proc_signal_has_unblocked(current)) { poll_complete(w,-EINTR); }
  }
  poll_waiter_t** link = &poll_waiters;
  while(*link != w) { link = &(*link)->next; }
  *link = w->next;
  w->parked = false;
  rc = w->result;
unlock:
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
  return rc;
}
static short poll_file(file_t* file) {
  if(file->ops->poll) { return file->ops->poll(file); }
  struct stat st;
  if(file->ops->stat && !file->ops->stat(file,&st) && (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
    return POLLIN|POLLOUT;
  }
  // A valid device without a readiness implementation is not declared ready.
  return POLLERR;
}
uint64_t poll_syscall(syscall_frame_t* frame) {
  struct pollfd* user=(void*)frame->rdi;
  uint64_t count=frame->rsi;
  int timeout=(int)frame->rdx, rc=0;
  if(!current || count > PROC_MAX_FILES) { return (frame->rax=-EINVAL); }
  current->syscall_defer_signals=true;
  size_t bytes=count*sizeof(*user);
  if(!user_buffer_valid(user,bytes,true)) { return (frame->rax=-EFAULT); }
  struct pollfd* fds=NULL; poll_subscription_t* subs=NULL;
  poll_waiter_t waiter = {.proc=current};
  if(count) {
    fds=kmalloc(bytes); subs=kmalloc(count*sizeof(*subs));
    if(subs) { memset(subs,0,count*sizeof(*subs)); }
    if(!fds || !subs) { rc=-ENOMEM; goto done; }
    if(!user_buffer_in(fds,user,bytes)) { rc=-EFAULT; goto done; }
    for(unsigned i=0;i<count;i++) {
      if(fds[i].fd < 0) { continue; }
      subs[i] = (poll_subscription_t){.file=proc_file_get(current,fds[i].fd,NULL), .fd=fds[i].fd,
        .group=proc_group(current), .events=fds[i].events, .changed=changed, .context=&waiter};
      if(subs[i].file) { poll_subscribe(&subs[i]); }
    }
  }
  uint64_t deadline=timeout>0 ? (uint64_t)ns_from_boot()+(uint64_t)timeout*1000000 : 0;
  waiter.deadline = deadline;
  for(;;) {
    uint64_t generation=poll_sequence(&waiter); rc=0;
    for(unsigned i=0;i<count;i++) {
      fds[i].revents=0;
      if(fds[i].fd<0) { continue; }
      // Pin objects for the entire call. Reuse of a descriptor never silently
      // redirects an already waiting poll to a different file.
      file_t* file=proc_file_get(current,fds[i].fd,NULL);
      if(!file || file!=subs[i].file) { fds[i].revents=POLLNVAL; }
      else {
        short ready=poll_file(file);
        if(ready&POLLIN) { ready |= POLLRDNORM; }
        if(ready&POLLOUT) { ready |= POLLWRNORM; }
        fds[i].revents=ready & (fds[i].events|POLLERR|POLLHUP|POLLNVAL);
      }
      if(file) { file_unref(file); }
      if(fds[i].revents) { rc++; }
    }
    if(rc || !timeout || (deadline && (uint64_t)ns_from_boot()>=deadline)) { break; }
    rc=poll_wait(&waiter,generation);
    if(rc<0) { break; }
  }
  if(rc>=0 && bytes && !user_buffer_out(user,fds,bytes)) { rc=-EFAULT; }
done:
  if(subs) {
    for(unsigned i=0; i<count; ++i) {
      if(subs[i].file) { poll_unsubscribe(&subs[i]); file_unref(subs[i].file); }
    }
  }
  kfree(subs); kfree(fds); return (frame->rax=rc);
}
