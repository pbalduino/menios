#include <errno.h>
#include <limits.h>
#include <kernel/futex.h>
#include <kernel/kernel.h>
#include <kernel/mutex.h>
#include <kernel/proc.h>
#include <kernel/tsc.h>
#include <kernel/smp_scheduler.h>

struct kmutex_wait_node {
  kmutex_wait_node_t* next;
  proc_info_p proc;
  uint64_t deadline;
  bool interruptible;
  int result;
};

static int finish(int err) {
  if(current) { current->err_no = err; }
  return -err;
}

int kmutex_init_recursive(kmutex_t* m) {
  if(!m) { return -EINVAL; }
  kmutex_init(m);
  m->recursive = true;
  return 0;
}

static void acquired(kmutex_t* m, proc_info_p task, uint64_t now) {
  m->owner = task;
  if(m->profile_hold_time) { m->acquired_us = now; }
  ++m->stats.acquisitions;
}

static int stop_waiting(kmutex_wait_node_t* w, uint64_t now) {
  if(w->interruptible && proc_signal_has_unblocked(w->proc)) { return EINTR; }
  if(w->deadline && now >= w->deadline) { return ETIMEDOUT; }
  return 0;
}

static void enqueue(kmutex_t* m, kmutex_wait_node_t* w) {
  if(m->waiters_tail) { m->waiters_tail->next = w; }
  else { m->waiters_head = w; }
  m->waiters_tail = w;
  ++m->stats.contentions;
  if(++m->stats.waiters > m->stats.peak_waiters) { m->stats.peak_waiters = m->stats.waiters; }
  w->proc->waiting_on_kmutex = true;
  w->proc->mutex_interruptible = w->interruptible;
  w->proc->wait_owner = m->owner;
  w->proc->donate_priority = true;
  // Keep the edge for future transitive boosts even at equal priority.
  if(w->proc->priority > m->owner->priority) { proc_update_donations(); }
}

static void unlink_waiter(kmutex_t* m, kmutex_wait_node_t* w) {
  kmutex_wait_node_t* prev = NULL;
  for(kmutex_wait_node_t* p = m->waiters_head; p; p = p->next) {
    if(p == w) {
      if(prev) { prev->next = p->next; } else { m->waiters_head = p->next; }
      if(m->waiters_tail == p) { m->waiters_tail = prev; }
      --m->stats.waiters;
      w->proc->waiting_on_kmutex = false;
      w->proc->mutex_interruptible = false;
      w->proc->wait_owner = NULL;
      w->proc->donate_priority = false;
      return;
    }
    prev = p;
  }
}

static int wait_locked(kmutex_t* m, bool timed, uint64_t us, bool interruptible) {
  int err = 0;
  uint64_t now = unix_time_us();
  uint64_t deadline = !timed ? 0 : us > UINT64_MAX - now ? UINT64_MAX : now + us;
  kmutex_wait_node_t w = {.proc = current, .deadline = deadline, .interruptible = interruptible};
  enqueue(m, &w);
  while(!w.result && !(err = stop_waiting(&w, unix_time_us()))) {
    proc_park_until(deadline);
    spinlock_unlock(&m->lock);
    proc_wait_parked();
    spinlock_lock(&m->lock);
  }
  if(!w.result) {
    // Timer expiry and signal wakeup may already have withdrawn this edge.
    bool donating = w.proc->donate_priority;
    unlink_waiter(m, &w);
    if(donating) { proc_update_donations(); }
  } else { err = w.result == 1 ? 0 : w.result; }
  if(err == EINTR) { ++m->stats.interruptions; }
  if(err == ETIMEDOUT) { ++m->stats.timeouts; }
  uint64_t elapsed = (uint64_t)unix_time_us() - now;
  m->stats.total_wait_us += elapsed;
  if(elapsed > m->stats.max_wait_us) { m->stats.max_wait_us = elapsed; }
  return err;
}

static int take(kmutex_t* m, bool try_only, bool timed, uint64_t ms, bool interruptible) {
  if(!m || !current) { return finish(EINVAL); }
  uint64_t remaining = ms > UINT64_MAX / 1000 ? UINT64_MAX : ms * 1000;
  uint64_t flags = interrupts_save_disable();
#ifdef MENIOS_KERNEL
  uint64_t start = timed && current->ap_kernel ? read_tsc() : 0;
  bool remote = smp_enter_mutex_service();
  if(remote && start) {
    uint64_t transit = tsc_ticks_to_ns(read_tsc() - start) / 1000;
    remaining = transit < remaining ? remaining - transit : 0;
  }
#endif
  spinlock_lock(&m->lock);
  int err = 0;
  if(!m->owner) { acquired(m, current, m->profile_hold_time ? unix_time_us() : 0); }
  else if(m->owner == current && m->recursive) {
    if(m->depth == UINT_MAX) { err = EAGAIN; } else { ++m->depth; }
  } else if(try_only) { err = EBUSY; }
  else if(proc_wait_cycle(current, m->owner)) { ++m->stats.deadlocks; err = EDEADLK; }
  else if(timed && !remaining) { ++m->stats.timeouts; err = ETIMEDOUT; }
  else {
    err = wait_locked(m, timed, remaining, interruptible);
  }
  spinlock_unlock(&m->lock);
#ifdef MENIOS_KERNEL
  if(remote) { smp_leave_mutex_service(); }
#endif
  interrupts_restore(flags);
  return finish(err);
}

int kmutex_lock(kmutex_t* m) { return take(m, false, false, 0, false); }
bool kmutex_trylock(kmutex_t* m) { return !take(m, true, false, 0, false); }
int kmutex_lock_timeout(kmutex_t* m, uint64_t ms) { return take(m, false, true, ms, false); }
int kmutex_lock_interruptible(kmutex_t* m) { return take(m, false, false, 0, true); }
int kmutex_lock_timeout_interruptible(kmutex_t* m, uint64_t ms) { return take(m, false, true, ms, true); }

static void handoff(kmutex_t* m, uint64_t now) {
  kmutex_wait_node_t* best = NULL;
  for(kmutex_wait_node_t* w = m->waiters_head; w; ) {
    kmutex_wait_node_t* next = w->next;
    int reason = stop_waiting(w, now);
    if(reason || w->proc->thread_finished || w->proc->state == PROC_STATE_TERMINATED) {
      unlink_waiter(m, w);
      w->result = reason ? reason : EINTR;
      proc_mark_ready(w->proc);
    } else if(!best || w->proc->priority > best->proc->priority) { best = w; }
    w = next;
  }
  if(best) {
    unlink_waiter(m, best);
    acquired(m, best->proc, now);
    best->result = 1;
    for(kmutex_wait_node_t* w = m->waiters_head; w; w = w->next) { w->proc->wait_owner = best->proc; }
    proc_mark_ready(best->proc);
  }
  proc_update_donations();
}

int kmutex_unlock(kmutex_t* m) {
  if(!m || !current) { return finish(EINVAL); }
  uint64_t flags = interrupts_save_disable();
#ifdef MENIOS_KERNEL
  bool remote = smp_enter_mutex_service();
#endif
  spinlock_lock(&m->lock);
  int err = 0;
  if(m->owner != current) { err = EPERM; }
  else if(m->depth) { --m->depth; }
  else {
    uint64_t now = (m->waiters_head || m->profile_hold_time) ? unix_time_us() : 0;
    if(m->profile_hold_time) {
      uint64_t held = now - m->acquired_us;
      m->stats.total_hold_us += held;
      if(held > m->stats.max_hold_us) { m->stats.max_hold_us = held; }
    }
    m->owner = NULL;
    if(m->waiters_head) { handoff(m, now); }
  }
  spinlock_unlock(&m->lock);
#ifdef MENIOS_KERNEL
  if(remote) { smp_leave_mutex_service(); }
#endif
  interrupts_restore(flags);
  return finish(err);
}

int kmutex_get_stats(kmutex_t* m, kmutex_stats_t* stats) {
  if(!m || !stats) { return -EINVAL; }
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&m->lock);
  *stats = m->stats;
  spinlock_unlock(&m->lock);
  interrupts_restore(flags);
  return 0;
}
