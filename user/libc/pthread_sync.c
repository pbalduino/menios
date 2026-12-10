#include <errno.h>
#include <limits.h>
#include <menios/futex.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>

static unsigned load(const unsigned* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void store(unsigned* p, unsigned value) { __atomic_store_n(p, value, __ATOMIC_RELEASE); }

static long futex(unsigned* addr, int shared, unsigned op, unsigned value, uint64_t timeout) {
  if(!shared) { op |= MENIOS_FUTEX_PRIVATE; }
  return __menios_syscall4(SYS_FUTEX, (long)addr, op, value, timeout);
}

static void wake(unsigned* word, int shared, unsigned count) {
  futex(word, shared, MENIOS_FUTEX_WAKE, count, 0);
}

static int wait_value(unsigned* word, int shared, unsigned value, const struct timespec* deadline, unsigned op) {
  uint64_t us = MENIOS_FUTEX_FOREVER;
  if(deadline) {
    if(deadline->tv_nsec < 0 || deadline->tv_nsec >= 1000000000L) { return EINVAL; }
    struct timespec now;
    if(clock_gettime(CLOCK_REALTIME, &now)) { return errno; }
    if(deadline->tv_sec < now.tv_sec ||
       (deadline->tv_sec == now.tv_sec && deadline->tv_nsec <= now.tv_nsec)) { return ETIMEDOUT; }
    uint64_t sec = (uint64_t)deadline->tv_sec - (uint64_t)now.tv_sec;
    long nsec = deadline->tv_nsec - now.tv_nsec;
    if(nsec < 0) { --sec; nsec += 1000000000L; }
    if(sec < UINT64_MAX / 1000000 - 1) { us = sec * 1000000 + (nsec + 999) / 1000; }
  }
  int err = -futex(word, shared, op, value, us);
  return err == EAGAIN || err == EINTR ? 0 : err;
}

static void guard(unsigned* word) {
  unsigned spins = 0;
  while(__atomic_exchange_n(word, 1, __ATOMIC_ACQUIRE)) {
    __asm__ volatile("pause");
    if(++spins == 64) { __menios_syscall0(SYS_YIELD); spins = 0; }
  }
}

int pthread_spin_init(pthread_spinlock_t* l, int shared) {
  if(!l || (shared != 0 && shared != 1)) { return EINVAL; }
  l->held = 0;
  return 0;
}
int pthread_spin_destroy(pthread_spinlock_t* l) { return load(&l->held) ? EBUSY : 0; }
int pthread_spin_trylock(pthread_spinlock_t* l) {
  return __atomic_exchange_n(&l->held, 1, __ATOMIC_ACQUIRE) ? EBUSY : 0;
}
int pthread_spin_lock(pthread_spinlock_t* l) { guard(&l->held); return 0; }
int pthread_spin_unlock(pthread_spinlock_t* l) { store(&l->held, 0); return 0; }

int pthread_mutex_init(pthread_mutex_t* m, const pthread_mutexattr_t* attr) {
  if(!m) { return EINVAL; }
  *m = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
  if(attr) { m->attr = *attr; }
  return 0;
}
int pthread_mutex_destroy(pthread_mutex_t* m) {
  unsigned owner = load(&m->owner);
  return owner && owner < MENIOS_FUTEX_UNRECOVERABLE ? EBUSY : 0;
}

int pthread_mutex_trylock(pthread_mutex_t* m) {
  unsigned tid = pthread_self();
  if(load(&m->owner) == tid && m->attr.type == PTHREAD_MUTEX_RECURSIVE) {
    if(m->depth == UINT_MAX) { return EAGAIN; }
    ++m->depth;
    return 0;
  }
  int err = 0;
  if(m->attr.robust || m->attr.protocol) {
    unsigned flags = (m->attr.robust ? MENIOS_FUTEX_ROBUST : 0) | (m->attr.protocol ? MENIOS_FUTEX_INHERIT : 0);
    err = -futex(&m->owner, m->attr.pshared, MENIOS_FUTEX_TRY_ACQUIRE, flags, 0);
    if(err && err != EOWNERDEAD) { return err; }
  } else {
    unsigned zero = 0;
    if(!__atomic_compare_exchange_n(&m->owner, &zero, tid, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { return EBUSY; }
  }
  m->inconsistent = err == EOWNERDEAD;
  m->depth = 1;
  return err;
}

int pthread_mutex_timedlock(pthread_mutex_t* m, const struct timespec* deadline) {
  for(;;) {
    unsigned owner = load(&m->owner);
    int err = pthread_mutex_trylock(m);
    if(err != EBUSY) { return err; }
    if(!owner || owner >= MENIOS_FUTEX_UNRECOVERABLE) { continue; }
    if(owner == pthread_self() && m->attr.type == PTHREAD_MUTEX_ERRORCHECK) { return EDEADLK; }
    err = wait_value(&m->owner, m->attr.pshared, owner, deadline, MENIOS_FUTEX_WAIT_OWNER);
    if(err) { return err; }
  }
}
int pthread_mutex_lock(pthread_mutex_t* m) { return pthread_mutex_timedlock(m, NULL); }
int pthread_mutex_consistent(pthread_mutex_t* m) {
  if(!m->attr.robust || load(&m->owner) != pthread_self() || !m->inconsistent) { return EINVAL; }
  m->inconsistent = 0;
  return 0;
}
int pthread_mutex_unlock(pthread_mutex_t* m) {
  if(load(&m->owner) != pthread_self()) { return EPERM; }
  if(m->depth > 1) { --m->depth; return 0; }
  if(m->attr.robust || m->attr.protocol) {
    unsigned next = m->inconsistent ? MENIOS_FUTEX_UNRECOVERABLE : 0;
    return -futex(&m->owner, m->attr.pshared, MENIOS_FUTEX_RELEASE, next, 0);
  }
  store(&m->owner, 0);
  wake(&m->owner, m->attr.pshared, UINT_MAX);
  return 0;
}

int pthread_cond_init(pthread_cond_t* c, const pthread_condattr_t* a) {
  if(!c) { return EINVAL; }
  *c = (pthread_cond_t){.pshared = a ? a->pshared : 0};
  return 0;
}
int pthread_cond_destroy(pthread_cond_t* c) { return load(&c->waiters) ? EBUSY : 0; }

struct cond_cleanup { pthread_cond_t* cond; pthread_mutex_t* mutex; };
static void relock(void* arg) {
  struct cond_cleanup* w = arg;
  __atomic_sub_fetch(&w->cond->waiters, 1, __ATOMIC_RELAXED);
  pthread_mutex_lock(w->mutex);
}
int pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* deadline) {
  int old;
  pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
  unsigned seq = load(&c->generation);
  __atomic_add_fetch(&c->waiters, 1, __ATOMIC_RELAXED);
  int err = pthread_mutex_unlock(m);
  if(err) {
    __atomic_sub_fetch(&c->waiters, 1, __ATOMIC_RELAXED);
    pthread_setcancelstate(old, NULL);
    return err;
  }
  struct cond_cleanup ctx = {c, m};
  pthread_cleanup_push(relock, &ctx);
  pthread_setcancelstate(old, NULL);
  pthread_testcancel();
  err = wait_value(&c->generation, c->pshared, seq, deadline, MENIOS_FUTEX_WAIT_CANCEL);
  pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
  pthread_cleanup_pop(0);
  __atomic_sub_fetch(&c->waiters, 1, __ATOMIC_RELAXED);
  int lock_err = pthread_mutex_lock(m);
  pthread_setcancelstate(old, NULL);
  return lock_err ? lock_err : err;
}
int pthread_cond_wait(pthread_cond_t* c, pthread_mutex_t* m) { return pthread_cond_timedwait(c, m, NULL); }
static int signal_cond(pthread_cond_t* c, unsigned count) {
  __atomic_add_fetch(&c->generation, 1, __ATOMIC_RELEASE);
  wake(&c->generation, c->pshared, count);
  return 0;
}
int pthread_cond_signal(pthread_cond_t* c) { return signal_cond(c, 1); }
int pthread_cond_broadcast(pthread_cond_t* c) { return signal_cond(c, UINT_MAX); }

static void reset_once(void* arg) {
  pthread_once_t* flag = arg;
  store(&flag->state, 0);
  wake(&flag->state, 0, UINT_MAX);
}
int pthread_once(pthread_once_t* flag, void (*routine)(void)) {
  while(load(&flag->state) != 2) {
    unsigned zero = 0;
    if(__atomic_compare_exchange_n(&flag->state, &zero, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      pthread_cleanup_push(reset_once, flag);
      routine();
      pthread_cleanup_pop(0);
      store(&flag->state, 2);
      wake(&flag->state, 0, UINT_MAX);
      break;
    }
    wait_value(&flag->state, 0, 1, NULL, MENIOS_FUTEX_WAIT);
  }
  return 0;
}

int pthread_barrier_init(pthread_barrier_t* b, const pthread_barrierattr_t* attr, unsigned count) {
  if(!b || !count) { return EINVAL; }
  *b = (pthread_barrier_t){.count = count, .pshared = attr ? attr->pshared : 0};
  return 0;
}
int pthread_barrier_destroy(pthread_barrier_t* b) {
  guard(&b->guard);
  int err = b->waiting ? EBUSY : 0;
  if(!err) { b->count = 0; }
  store(&b->guard, 0);
  return err;
}
int pthread_barrier_timedwait(pthread_barrier_t* b, const struct timespec* deadline) {
  guard(&b->guard);
  if(!b->count) { store(&b->guard, 0); return EINVAL; }
  unsigned gen = b->generation;
  if(++b->waiting == b->count) {
    b->waiting = 0;
    ++b->generation;
    wake(&b->generation, b->pshared, UINT_MAX);
    store(&b->guard, 0);
    return PTHREAD_BARRIER_SERIAL_THREAD;
  }
  int err = 0;
  do {
    store(&b->guard, 0);
    err = wait_value(&b->generation, b->pshared, gen, deadline, MENIOS_FUTEX_WAIT);
    guard(&b->guard);
  } while(!err && gen == b->generation);
  if(gen == b->generation) { --b->waiting; } else { err = 0; }
  store(&b->guard, 0);
  return err;
}
int pthread_barrier_wait(pthread_barrier_t* b) { return pthread_barrier_timedwait(b, NULL); }

int pthread_rwlock_init(pthread_rwlock_t* r, const pthread_rwlockattr_t* a) {
  if(!r) { return EINVAL; }
  *r = (pthread_rwlock_t)PTHREAD_RWLOCK_INITIALIZER;
  if(a) { r->attr = *a; }
  return 0;
}
int pthread_rwlock_destroy(pthread_rwlock_t* r) {
  guard(&r->guard);
  int err = r->readers || r->writer || r->queued_writers ? EBUSY : 0;
  store(&r->guard, 0);
  return err;
}
static void rw_changed(pthread_rwlock_t* r) {
  ++r->generation;
  wake(&r->generation, r->attr.pshared, UINT_MAX);
}
static int rw_acquire(pthread_rwlock_t* r, int write, int try_only, const struct timespec* deadline) {
  guard(&r->guard);
  if(write) { ++r->queued_writers; }
  int err = 0;
  while(r->writer || (write ? r->readers : (r->attr.kind && r->queued_writers))) {
    if(try_only) { err = EBUSY; break; }
    unsigned seq = r->generation;
    store(&r->guard, 0);
    err = wait_value(&r->generation, r->attr.pshared, seq, deadline, MENIOS_FUTEX_WAIT);
    guard(&r->guard);
    if(err) { break; }
  }
  if(write) {
    --r->queued_writers;
    if(!err) { r->writer = pthread_self(); }
    else if(!r->queued_writers && r->attr.kind) { rw_changed(r); }
  } else if(!err) {
    if(r->readers == UINT_MAX) { err = EAGAIN; } else { ++r->readers; }
  }
  store(&r->guard, 0);
  return err;
}
int pthread_rwlock_rdlock(pthread_rwlock_t* r) { return rw_acquire(r, 0, 0, NULL); }
int pthread_rwlock_wrlock(pthread_rwlock_t* r) { return rw_acquire(r, 1, 0, NULL); }
int pthread_rwlock_tryrdlock(pthread_rwlock_t* r) { return rw_acquire(r, 0, 1, NULL); }
int pthread_rwlock_trywrlock(pthread_rwlock_t* r) { return rw_acquire(r, 1, 1, NULL); }
int pthread_rwlock_timedrdlock(pthread_rwlock_t* r, const struct timespec* d) { return rw_acquire(r, 0, 0, d); }
int pthread_rwlock_timedwrlock(pthread_rwlock_t* r, const struct timespec* d) { return rw_acquire(r, 1, 0, d); }
int pthread_rwlock_unlock(pthread_rwlock_t* r) {
  int err = 0;
  guard(&r->guard);
  if(r->writer && r->writer == pthread_self()) { r->writer = 0; }
  else if(r->readers) { --r->readers; } else { err = EPERM; }
  if(!err && !r->readers) { rw_changed(r); }
  store(&r->guard, 0);
  return err;
}
