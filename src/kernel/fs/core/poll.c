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
  bool done;
  int result;
} poll_waiter_t;
static spinlock_t poll_lock;
static poll_waiter_t* poll_waiters;
static uint64_t poll_generation;

static void poll_complete(poll_waiter_t* w, int result) {
  w->result=result; w->done=true;
  if(w->proc == current) { w->proc->state=PROC_STATE_RUNNING; }
  else { proc_mark_ready(w->proc); }
}
// Producers call after publishing state, and never wait for a consumer. No
// backend lock is acquired here; scans never hold poll_lock across callbacks.
void poll_notify(void) {
  uint64_t flags=interrupts_save_disable(); spinlock_lock(&poll_lock);
  poll_generation++;
  for(poll_waiter_t* w=poll_waiters; w; w=w->next) {
    if(!w->done) { poll_complete(w,0); }
  }
  spinlock_unlock(&poll_lock); interrupts_restore(flags);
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
static uint64_t poll_sequence(void) {
  uint64_t flags=interrupts_save_disable(); spinlock_lock(&poll_lock);
  uint64_t result=poll_generation;
  spinlock_unlock(&poll_lock); interrupts_restore(flags); return result;
}
static int poll_wait(uint64_t generation, uint64_t deadline) {
  uint64_t flags=interrupts_save_disable(); spinlock_lock(&poll_lock);
  int rc=0;
  if(proc_signal_has_unblocked(current)) { rc=-EINTR; goto unlock; }
  if(generation != poll_generation) { goto unlock; }
  if(deadline && (uint64_t)ns_from_boot() >= deadline) { goto unlock; }
  poll_waiter_t w={.proc=current,.deadline=deadline,.next=poll_waiters};
  poll_waiters=&w;
  current->syscall_defer_signals=true;
  current->state=PROC_STATE_WAITING; proc_request_yield();
  spinlock_unlock(&poll_lock);
  for(;;) {
    disable_interrupts(); spinlock_lock(&poll_lock);
    bool done=w.done; spinlock_unlock(&poll_lock);
    if(done) { break; }
#ifdef MENIOS_HOST_TEST
    extern void poll_test_cycle(void);
    poll_test_cycle();
#else
    asm volatile("sti; hlt" ::: "memory");
#endif
  }
  spinlock_lock(&poll_lock);
  poll_waiter_t** link=&poll_waiters;
  while(*link != &w) { link=&(*link)->next; }
  *link=w.next; rc=w.result;
unlock:
  spinlock_unlock(&poll_lock); interrupts_restore(flags); return rc;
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
  struct pollfd* fds=NULL; file_t** files=NULL;
  if(count) {
    fds=kmalloc(bytes); files=kmalloc(count*sizeof(*files));
    if(files) { memset(files,0,count*sizeof(*files)); }
    if(!fds || !files) { rc=-ENOMEM; goto done; }
    if(!user_buffer_in(fds,user,bytes)) { rc=-EFAULT; goto done; }
    for(unsigned i=0;i<count;i++) {
      if(fds[i].fd>=0) { files[i]=proc_file_get(current,fds[i].fd,NULL); }
    }
  }
  uint64_t deadline=timeout>0 ? (uint64_t)ns_from_boot()+(uint64_t)timeout*1000000 : 0;
  for(;;) {
    uint64_t generation=poll_sequence(); rc=0;
    for(unsigned i=0;i<count;i++) {
      fds[i].revents=0;
      if(fds[i].fd<0) { continue; }
      // Pin objects for the entire call. Reuse of a descriptor never silently
      // redirects an already waiting poll to a different file.
      file_t* file=proc_file_get(current,fds[i].fd,NULL);
      if(!file || file!=files[i]) { fds[i].revents=POLLNVAL; }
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
    rc=poll_wait(generation,deadline);
    if(rc<0) { break; }
  }
  if(rc>=0 && bytes && !user_buffer_out(user,fds,bytes)) { rc=-EFAULT; }
done:
  if(files) { for(unsigned i=0;i<count;i++) { if(files[i]) { file_unref(files[i]); } } }
  kfree(files); kfree(fds); return (frame->rax=rc);
}
