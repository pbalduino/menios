#include "poll_internal.h"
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
#include <sys/select.h>
#include <sys/epoll.h>

#ifdef MENIOS_UACCESS_SELFTEST
#include <kernel/mman.h>
#include <kernel/vm.h>

// Private boot fixture, never entered in the scheduler or process table.
static struct {
  proc_info_t task;
  struct pollfd* output;
  file_t* writer;
  bool delivered;
} copy_fixture;
#endif

_Static_assert(sizeof(struct pollfd) == 8, "poll descriptor ABI");
spinlock_t poll_lock;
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

void poll_unsubscribe_locked(poll_subscription_t* s) {
  poll_subscription_t** link = &s->file->subscriptions;
  while(*link && *link != s) { link = &(*link)->next; }
  if(*link) { *link = s->next; }
}

void poll_unsubscribe(poll_subscription_t* s) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  poll_unsubscribe_locked(s);
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
}

void poll_file_final(file_t* file) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  while(file->subscriptions) {
    poll_subscription_t* sub = file->subscriptions;
    file->subscriptions = sub->next;
    // Temporary waiters pin the file. Only weak, persistent watches survive
    // until final destruction and they detach without entering a backend.
    if(sub->final) { sub->final(sub); }
  }
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
}

static void notify_subscribers(file_t* file, short events, proc_info_p group, int fd) {
  if(!file) { return; }
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  for(poll_subscription_t* s = file->subscriptions; s; s = s->next) {
    if(group && (s->group != group || s->fd != fd)) { continue; }
    if(group) { __atomic_store_n(&s->fd_closed, true, __ATOMIC_RELEASE); }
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

void poll_waiter_changed(void* context) {
  poll_waiter_t* w = context;
  ++w->generation;
  if(w->parked && !w->done) { poll_complete(w,0); }
}
// Timer interrupt, before the scheduler may switch stacks. Independent of NICs.
void poll_tick(void) {
  uint64_t flags=interrupts_save_disable(); spinlock_lock(&poll_lock);
  uint64_t now = poll_waiters ? ns_from_boot() : 0;
  for(poll_waiter_t* w=poll_waiters; w; w=w->next) {
    if(w->done) { continue; }
    if(proc_signal_has_unblocked(w->proc)) { poll_complete(w,-EINTR); }
    else if(w->deadline && now >= w->deadline) { poll_complete(w,0); }
  }
  spinlock_unlock(&poll_lock); interrupts_restore(flags);
}
uint64_t poll_sequence(poll_waiter_t* w) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&poll_lock);
  uint64_t gen = w->generation;
  spinlock_unlock(&poll_lock);
  interrupts_restore(flags);
  return gen;
}

int poll_wait(poll_waiter_t* w, uint64_t generation) {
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
#ifdef MENIOS_UACCESS_SELFTEST
    if(current == &copy_fixture.task) {
      spinlock_unlock(&poll_lock);
      // Deliver one pipe event after enrollment, while the waiter owns its
      // kernel snapshot. Keep the private task off the real scheduler.
      bool writable, user;
      bool delivered = !copy_fixture.delivered &&
                       kmprotect(copy_fixture.output, PAGE_SIZE, PROT_READ) == 0 &&
                       pmm_get_mapping(current->address_space_root, (uintptr_t)copy_fixture.output,
                                       NULL, &writable, &user) && user && !writable &&
                       file_write_kernel(copy_fixture.writer, "p", 1) == 1;
      spinlock_lock(&poll_lock);
      copy_fixture.delivered = delivered && w->done;
      if(!copy_fixture.delivered) { poll_complete(w, -EIO); }
      continue;
    }
#endif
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
short poll_file(file_t* file) {
  if(!file->ops) { return POLLERR; }
  if(file->ops->poll) { return file->ops->poll(file); }
  struct stat st;
  if(file->ops->stat && !file->ops->stat(file,&st) && (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
    return POLLIN|POLLOUT;
  }
  // A valid device without a readiness implementation is not declared ready.
  return POLLERR;
}
static int poll_descriptors(struct pollfd* fds, unsigned count, uint64_t deadline, bool immediate, bool selecting) {
  poll_waiter_t waiter = {.proc=current, .deadline=deadline};
  poll_subscription_t* subs = NULL;
  int rc = 0;
  if(count) {
    subs = kmalloc(count * sizeof(*subs));
    if(!subs) { return -ENOMEM; }
    memset(subs,0,count*sizeof(*subs));
    for(unsigned i=0;i<count;i++) {
      if(fds[i].fd < 0) { continue; }
      // Register before another BSP task can replace this descriptor, even
      // with a dup of the very same open file description.
      uint64_t flags = interrupts_save_disable();
      subs[i] = (poll_subscription_t){.file=proc_file_get(current,fds[i].fd,NULL), .fd=fds[i].fd,
        .group=proc_group(current), .events=fds[i].events, .changed=poll_waiter_changed, .context=&waiter};
      if(subs[i].file) { poll_subscribe(&subs[i]); }
      interrupts_restore(flags);
    }
  }
  for(;;) {
    uint64_t generation=poll_sequence(&waiter); rc=0;
    for(unsigned i=0;i<count;i++) {
      fds[i].revents=0;
      if(fds[i].fd<0) { continue; }
      // Pin objects for the entire call. Reuse of a descriptor never silently
      // redirects an already waiting poll to a different file.
      file_t* file=proc_file_get(current,fds[i].fd,NULL);
      if(!file || file!=subs[i].file || __atomic_load_n(&subs[i].fd_closed, __ATOMIC_ACQUIRE)) { fds[i].revents=POLLNVAL; }
      else {
        short ready=poll_file(file);
        if(ready&POLLIN) { ready |= POLLRDNORM; }
        if(ready&POLLOUT) { ready |= POLLWRNORM; }
        short report = fds[i].events | POLLNVAL;
        if(!selecting || (report & (POLLIN|POLLOUT))) { report |= POLLERR; }
        if(!selecting || (report & POLLIN)) { report |= POLLHUP; }
        fds[i].revents=ready & report;
      }
      if(file) { file_unref(file); }
      if(fds[i].revents) { rc++; }
    }
    if(rc || immediate || (deadline && (uint64_t)ns_from_boot()>=deadline)) { break; }
    rc=poll_wait(&waiter,generation);
    if(rc<0) { break; }
  }
  if(subs) {
    for(unsigned i=0; i<count; ++i) {
      if(subs[i].file) { poll_unsubscribe(&subs[i]); file_unref(subs[i].file); }
    }
  }
  kfree(subs); return rc;
}

static int deadline_from_user(uintptr_t ptr, bool timeval, uint64_t* deadline, bool* immediate) {
  if(!ptr) { return 0; }
  struct timespec t;
  if(timeval) {
    struct timeval tv;
    if(!user_buffer_in(&tv,(void*)ptr,sizeof(tv))) { return -EFAULT; }
    if(tv.tv_usec < 0 || tv.tv_usec >= 1000000) { return -EINVAL; }
    t = (struct timespec){tv.tv_sec,tv.tv_usec * 1000};
  } else if(!user_buffer_in(&t,(void*)ptr,sizeof(t))) { return -EFAULT; }
  if(t.tv_sec < 0 || t.tv_nsec < 0 || t.tv_nsec >= 1000000000L) { return -EINVAL; }
  uint64_t now = ns_from_boot();
  *immediate = !t.tv_sec && !t.tv_nsec;
  uint64_t room = UINT64_MAX - now;
  *deadline = (uint64_t)t.tv_nsec > room || (uint64_t)t.tv_sec > (room - t.tv_nsec)/1000000000 ?
              UINT64_MAX : now + (uint64_t)t.tv_sec*1000000000 + t.tv_nsec;
  return 0;
}

static int masked_poll(struct pollfd* fds, unsigned count, uint64_t deadline, bool immediate, uintptr_t mask_ptr, bool selecting) {
  if(!mask_ptr) { return poll_descriptors(fds,count,deadline,immediate,selecting); }
  sigset_t mask;
  if(!user_buffer_in(&mask,(void*)mask_ptr,sizeof(mask))) { return -EFAULT; }
  if(mask & ~SIGNAL_ALLOWED_MASK) { return -EINVAL; }

  uint64_t flags = interrupts_save_disable();
  uint32_t old = current->signal_blocked;
  proc_signal_set_blocked(current,mask);
  // Signals remain pending until the waiter is registered or the syscall unwinds.
  int rc = poll_descriptors(fds,count,deadline,immediate,selecting);
  if(rc == -EINTR && !proc_cancel_requested(current)) {
    current->masked_wait_oldmask = old;
    current->masked_wait_interrupted = true;
  } else { proc_signal_set_blocked(current,old); }
  interrupts_restore(flags);
  return rc;
}

static int select_call(syscall_frame_t* f) {
  if(f->rdi > FD_SETSIZE) { return -EINVAL; }
  fd_set* user[3] = {(void*)f->rsi,(void*)f->rdx,(void*)f->r10};
  fd_set input[3] = {0}, output[3] = {0};
  for(unsigned j=0; j<3; ++j) {
    if(user[j] && (!user_buffer_valid(user[j],sizeof(fd_set),true) ||
                   !user_buffer_in(&input[j],user[j],sizeof(fd_set)))) { return -EFAULT; }
  }
  bool immediate = false, timeval = f->rax == SYS_SELECT;
  uint64_t deadline = 0;
  int rc = deadline_from_user(f->r8,timeval,&deadline,&immediate);
  if(rc < 0) { return rc; }
  // The SDK leaves timeval and timespec unchanged for all wait variants.
  struct pollfd fds[FD_SETSIZE];
  unsigned count = 0;
  for(unsigned fd=0; fd<f->rdi; ++fd) {
    short events = 0;
    if(FD_ISSET(fd,&input[0])) { events |= POLLIN; }
    if(FD_ISSET(fd,&input[1])) { events |= POLLOUT; }
    if(FD_ISSET(fd,&input[2])) { events |= POLLPRI; }
    if(events) { fds[count++] = (struct pollfd){fd,events,0}; }
  }
  rc = masked_poll(fds,count,deadline,immediate,timeval ? 0 : f->r9,true);
  if(rc < 0) { return rc; }
  int bits = 0;
  for(unsigned i=0; i<count; ++i) {
    int fd = fds[i].fd;
    short ready = fds[i].revents;
    if(ready & POLLNVAL) { return -EBADF; }
    const short report[3] = {POLLIN|POLLHUP|POLLERR, POLLOUT|POLLERR, POLLPRI};
    for(unsigned j=0; j<3; ++j) {
      if(FD_ISSET(fd,&input[j]) && (ready & report[j])) { FD_SET(fd,&output[j]); ++bits; }
    }
  }
  for(unsigned j=0; j<3; ++j) {
    if(user[j] && !user_buffer_out(user[j],&output[j],sizeof(fd_set))) { return -EFAULT; }
  }
  return bits;
}

uint64_t poll_syscall(syscall_frame_t* f) {
  if(!current) { return f->rax = -EINVAL; }
  current->syscall_defer_signals = true;
  if(f->rax == SYS_SELECT || f->rax == SYS_PSELECT) { return f->rax = select_call(f); }
  if(f->rsi > PROC_MAX_FILES) { return f->rax = -EINVAL; }
  unsigned count = f->rsi;
  uint64_t deadline = 0;
  bool immediate = false;
  uintptr_t mask_ptr = 0;
  if(f->rax == SYS_PPOLL) {
    int rc = deadline_from_user(f->rdx,false,&deadline,&immediate);
    if(rc < 0) { return f->rax = rc; }
    mask_ptr = f->r10;
  } else {
    int ms = (int)f->rdx;
    immediate = ms == 0;
    if(ms > 0) { deadline = (uint64_t)ns_from_boot() + (uint64_t)ms * 1000000; }
  }
  struct pollfd* user = (void*)f->rdi;
  size_t bytes = count * sizeof(*user);
  if(!user_buffer_valid(user,bytes,true)) { return f->rax = -EFAULT; }
  struct pollfd* fds = count ? kmalloc(bytes) : NULL;
  if(count && !fds) { return f->rax = -ENOMEM; }
  int rc = 0;
  if(bytes && !user_buffer_in(fds,user,bytes)) { rc = -EFAULT; }
  else {
    rc = masked_poll(fds,count,deadline,immediate,mask_ptr,false);
    if(rc >= 0 && bytes && !user_buffer_out(user,fds,bytes)) { rc = -EFAULT; }
  }
  kfree(fds);
  return f->rax = rc;
}

#ifdef MENIOS_UACCESS_SELFTEST
bool poll_copy_out_selftest(void) {
  uint64_t flags = interrupts_save_disable();
  proc_info_p original = current;
  proc_info_p task = &copy_fixture.task;
  task->address_space_root = pmm_clone_kernel_address_space();
  if(!task->address_space_root) {
    interrupts_restore(flags);
    return false;
  }
  task->user_mode = true;
  task->mmap_base = VM_MMAP_BASE;
  task->mmap_limit = VM_MMAP_LIMIT;
  task->state = PROC_STATE_RUNNING;
  proc_file_table_initialize(task);
  current = task;

  bool ok = false;
  file_t* reader = NULL;
  copy_fixture.delivered = false;
  copy_fixture.writer = NULL;
  copy_fixture.output = kmmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if(copy_fixture.output != MAP_FAILED && pipe_create(&reader, &copy_fixture.writer) == 0) {
    int fd = proc_file_install(task, reader, 0);
    struct pollfd input = {.fd = fd, .events = POLLIN, .revents = -1};
    struct pollfd result;
    syscall_frame_t frame = {.rax = SYS_POLL, .rdi = (uintptr_t)copy_fixture.output,
                             .rsi = 1, .rdx = (uint64_t)-1};
    ok = fd >= 0 && uaccess_write(task, copy_fixture.output, &input, sizeof(input)) &&
         (int64_t)poll_syscall(&frame) == -EFAULT && copy_fixture.delivered &&
         !poll_waiters && !reader->subscriptions &&
         uaccess_read(task, &result, copy_fixture.output, sizeof(result)) &&
         !memcmp(&result, &input, sizeof(input)) &&
         kmprotect(copy_fixture.output, PAGE_SIZE, PROT_READ | PROT_WRITE) == 0;
    frame.rax = SYS_POLL;
    frame.rdx = 0;
    ok = ok && poll_syscall(&frame) == 1 &&
         uaccess_read(task, &result, copy_fixture.output, sizeof(result)) &&
         result.fd == fd && result.events == POLLIN && result.revents == POLLIN;
    if(fd >= 0) { proc_file_close(task, fd); }
    file_unref(reader);
    file_unref(copy_fixture.writer);
  }
  vm_unmap_all(task);
  current = original;
  pmm_free_pages(task->address_space_root, 1);
  memset(&copy_fixture, 0, sizeof(copy_fixture));
  interrupts_restore(flags);
  return ok;
}
#endif
