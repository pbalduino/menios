#include <errno.h>
#include <limits.h>
#include <menios/pthread_internal.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <stdint.h>
#include <stdlib.h>
#include <threads.h>

struct thread_start { thrd_start_t func; void* arg; };
struct __menios_cnd_waiter { struct __menios_cnd_waiter* next; int ready; };

static int thread_status(int error) {
  if(!error) { return thrd_success; }
  return error == ENOMEM ? thrd_nomem : thrd_error;
}

static void* start(void* opaque) {
  struct thread_start args = *(struct thread_start*)opaque;
  free(opaque);
  return (void*)(intptr_t)args.func(args.arg);
}

int thrd_create(thrd_t* thread, thrd_start_t func, void* arg) {
  if(!thread || !func) { return thrd_error; }
  struct thread_start* args = malloc(sizeof(*args));
  if(!args) { return thrd_nomem; }
  *args = (struct thread_start){func, arg};
  int error = pthread_create(thread, NULL, start, args);
  if(error) { free(args); }
  return thread_status(error);
}
int thrd_join(thrd_t thread, int* result) {
  void* value;
  int error = pthread_join(thread, &value);
  if(!error && result) { *result = (int)(intptr_t)value; }
  return thread_status(error);
}
int thrd_detach(thrd_t t) { return thread_status(pthread_detach(t)); }
void thrd_exit(int result) { pthread_exit((void*)(intptr_t)result); }
thrd_t thrd_current(void) { return pthread_self(); }
int thrd_equal(thrd_t a, thrd_t b) { return pthread_equal(a, b); }
void thrd_yield(void) { __menios_syscall0(SYS_YIELD); }
int thrd_sleep(const struct timespec* duration, struct timespec* rest) {
  if(!nanosleep(duration, rest)) { return 0; }
  return errno == EINTR ? -1 : -2;
}

void call_once(once_flag* flag, void (*func)(void)) {
  unsigned expected = 0;
  if(__atomic_compare_exchange_n(&flag->state, &expected, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
    func();
    __atomic_store_n(&flag->state, 2, __ATOMIC_RELEASE);
  } else {
    while(__atomic_load_n(&flag->state, __ATOMIC_ACQUIRE) != 2) { thrd_yield(); }
  }
}

int tss_create(tss_t* key, tss_dtor_t dtor) { return thread_status(pthread_key_create(key, dtor)); }
void tss_delete(tss_t key) { pthread_key_delete(key); }
void* tss_get(tss_t key) { return pthread_getspecific(key); }
int tss_set(tss_t key, void* value) { return thread_status(pthread_setspecific(key, value)); }

int mtx_init(mtx_t* mutex, int type) {
  if(!mutex || (type & ~(mtx_recursive | mtx_timed))) { return thrd_error; }
  *mutex = (mtx_t){.type = type};
  return thrd_success;
}
void mtx_destroy(mtx_t* mutex) { (void)mutex; }

int mtx_trylock(mtx_t* mutex) {
  void* self = __menios_pthread_context();
  void* expected = NULL;
  if(__atomic_compare_exchange_n(&mutex->owner, &expected, self, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
    mutex->depth = 1;
    return thrd_success;
  }
  if(expected != self || !(mutex->type & mtx_recursive)) { return thrd_busy; }
  if(mutex->depth == UINT_MAX) { return thrd_error; }
  mutex->depth++;
  return thrd_success;
}

static int deadline_status(const struct timespec* deadline) {
  if(!deadline) { return thrd_success; }
  struct timespec now;
  if(deadline->tv_nsec < 0 || deadline->tv_nsec >= 1000000000 || !timespec_get(&now, TIME_UTC)) {
    return thrd_error;
  }
  if(now.tv_sec > deadline->tv_sec || (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec)) {
    return thrd_timedout;
  }
  return thrd_success;
}
int mtx_timedlock(mtx_t* mutex, const struct timespec* deadline) {
  int result;
  while((result = mtx_trylock(mutex)) == thrd_busy) {
    result = deadline_status(deadline);
    if(result != thrd_success) { break; }
    thrd_yield();
  }
  return result;
}
int mtx_lock(mtx_t* mutex) { return mtx_timedlock(mutex, NULL); }
int mtx_unlock(mtx_t* mutex) {
  if(__atomic_load_n(&mutex->owner, __ATOMIC_RELAXED) != __menios_pthread_context()) { return thrd_error; }
  if(!--mutex->depth) { __atomic_store_n(&mutex->owner, NULL, __ATOMIC_RELEASE); }
  return thrd_success;
}

int cnd_init(cnd_t* cond) {
  if(!cond) { return thrd_error; }
  *cond = (cnd_t){0};
  return thrd_success;
}
void cnd_destroy(cnd_t* cond) { (void)cond; }
static void lock_condition(cnd_t* cond) {
  while(__atomic_exchange_n(&cond->lock, 1, __ATOMIC_ACQUIRE)) { thrd_yield(); }
}
static void unlock_condition(cnd_t* cond) { __atomic_store_n(&cond->lock, 0, __ATOMIC_RELEASE); }

static int wake_condition(cnd_t* cond, int all) {
  lock_condition(cond);
  while(cond->waiters) {
    struct __menios_cnd_waiter* waiter = cond->waiters;
    cond->waiters = waiter->next;
    __atomic_store_n(&waiter->ready, 1, __ATOMIC_RELEASE);
    if(!all) { break; }
  }
  unlock_condition(cond);
  return thrd_success;
}
int cnd_signal(cnd_t* cond) { return wake_condition(cond, 0); }
int cnd_broadcast(cnd_t* cond) { return wake_condition(cond, 1); }

int cnd_timedwait(cnd_t* cond, mtx_t* mutex, const struct timespec* deadline) {
  struct __menios_cnd_waiter waiter = {0};
  lock_condition(cond);
  if(mtx_unlock(mutex) != thrd_success) { unlock_condition(cond); return thrd_error; }
  waiter.next = cond->waiters;
  cond->waiters = &waiter;
  unlock_condition(cond);
  int result = thrd_success;
  while(!__atomic_load_n(&waiter.ready, __ATOMIC_ACQUIRE)) {
    result = deadline_status(deadline);
    if(result != thrd_success) {
      lock_condition(cond);
      if(waiter.ready) { result = thrd_success; }
      else {
        struct __menios_cnd_waiter** link = &cond->waiters;
        while(*link != &waiter) { link = &(*link)->next; }
        *link = waiter.next;
      }
      unlock_condition(cond);
      break;
    }
    thrd_yield();
  }
  return mtx_lock(mutex) == thrd_success ? result : thrd_error;
}
int cnd_wait(cnd_t* cond, mtx_t* mutex) { return cnd_timedwait(cond, mutex, NULL); }
