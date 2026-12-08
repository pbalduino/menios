#include <kernel/socket.h>
#include <kernel/proc.h>
#include <kernel/kernel.h>
#include <kernel/signal.h>
#include <kernel/tsc.h>
#include <errno.h>

#ifdef MENIOS_HOST_TEST
extern void socket_wait_test_cycle(void);
#endif

typedef struct socket_waiter {
  struct socket_waiter* next;
  socket_endpoint_t* socket;
  proc_info_p proc;
  unsigned events;
  uint64_t deadline;
  bool done;
  int result;
} socket_waiter_t;
static spinlock_t socket_wait_lock;
static socket_waiter_t* socket_waiters;

static void socket_wait_complete(socket_waiter_t* waiter, int result) {
  waiter->result = result;
  waiter->done = true;
  if(waiter->proc == current) { waiter->proc->state = PROC_STATE_RUNNING; }
  else { proc_mark_ready(waiter->proc); }
}
void socket_wake(socket_endpoint_t* socket, unsigned events) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&socket_wait_lock);
  for(socket_waiter_t* w = socket_waiters; w; w = w->next) {
    if(!w->done && w->socket == socket && (w->events & events)) { socket_wait_complete(w, 0); }
  }
  spinlock_unlock(&socket_wait_lock);
  interrupts_restore(flags);
}
// Called by the network worker outside net_lock. Timers/signals and ARP/TX
// retries are serviced even when no NIC is present and no packet arrives.
void socket_wait_poll(void) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&socket_wait_lock);
  uint64_t now = ns_from_boot();
  for(socket_waiter_t* w = socket_waiters; w; w = w->next) {
    if(w->done) { continue; }
    if(proc_signal_has_unblocked(w->proc)) { socket_wait_complete(w, -EINTR); }
    else if(w->deadline && now >= w->deadline) { socket_wait_complete(w, -EAGAIN); }
    else if(w->events & SOCKET_EVENT_WRITE) { socket_wait_complete(w, 0); }
  }
  spinlock_unlock(&socket_wait_lock);
  interrupts_restore(flags);
}
int socket_wait(socket_endpoint_t* socket, unsigned events, uint64_t generation, uint64_t deadline) {
  if(!current) { return -EINVAL; }
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&socket_wait_lock);
  if(__atomic_load_n(&socket->generation, __ATOMIC_ACQUIRE) != generation) {
    spinlock_unlock(&socket_wait_lock); interrupts_restore(flags); return 0;
  }
  if(proc_signal_has_unblocked(current) || (deadline && (uint64_t)ns_from_boot() >= deadline)) {
    int rc = proc_signal_has_unblocked(current) ? -EINTR : -EAGAIN;
    spinlock_unlock(&socket_wait_lock); interrupts_restore(flags); return rc;
  }
  socket_waiter_t waiter = {.socket=socket,.proc=current,.events=events,.deadline=deadline,.next=socket_waiters};
  socket_waiters = &waiter;
  current->syscall_defer_signals = true;
  current->state = PROC_STATE_WAITING;
  proc_request_yield();
  spinlock_unlock(&socket_wait_lock);
  for(;;) {
    // Recheck with interrupts disabled; sti;hlt is atomic with respect to IRQ
    // delivery on the scheduler CPU. The stack node lives until it is unlinked.
    disable_interrupts();
    spinlock_lock(&socket_wait_lock);
    bool done = waiter.done;
    spinlock_unlock(&socket_wait_lock);
    if(done) { break; }
#ifndef MENIOS_HOST_TEST
    asm volatile("sti; hlt" ::: "memory");
#else
    socket_wait_test_cycle();
#endif
  }
  spinlock_lock(&socket_wait_lock);
  socket_waiter_t** link = &socket_waiters;
  while(*link != &waiter) { link = &(*link)->next; }
  *link = waiter.next;
  spinlock_unlock(&socket_wait_lock);
  interrupts_restore(flags);
  return waiter.result;
}
