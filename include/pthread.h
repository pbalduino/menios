#ifndef MENIOS_INCLUDE_PTHREAD_H
#define MENIOS_INCLUDE_PTHREAD_H

#include <limits.h>
#include <stddef.h>
#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int pthread_t;
typedef unsigned int pthread_key_t;

struct timespec;
#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED 1
#define PTHREAD_MUTEX_NORMAL 0
#define PTHREAD_MUTEX_DEFAULT PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_RECURSIVE 1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_STALLED 0
#define PTHREAD_MUTEX_ROBUST 1
#define PTHREAD_PRIO_NONE 0
#define PTHREAD_PRIO_INHERIT 1
#define PTHREAD_BARRIER_SERIAL_THREAD (-1)
#define PTHREAD_RWLOCK_PREFER_READER_NP 0
#define PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP 1
#define PTHREAD_MUTEX_INITIALIZER {0}
#define PTHREAD_COND_INITIALIZER {0}
#define PTHREAD_RWLOCK_INITIALIZER {0}
#define PTHREAD_ONCE_INIT {0}

typedef struct { int pshared, type, robust, protocol; } pthread_mutexattr_t;
typedef struct { unsigned owner, depth, inconsistent; pthread_mutexattr_t attr; } pthread_mutex_t;
typedef struct { int pshared; } pthread_condattr_t;
typedef struct { unsigned generation, waiters; int pshared; } pthread_cond_t;
typedef struct { int pshared; } pthread_barrierattr_t;
typedef struct { unsigned guard, generation, waiting, count; int pshared; } pthread_barrier_t;
typedef struct { unsigned held; } pthread_spinlock_t;
typedef struct { int pshared, kind; } pthread_rwlockattr_t;
typedef struct {
  unsigned guard, generation, readers, writer, queued_writers;
  pthread_rwlockattr_t attr;
} pthread_rwlock_t;
typedef struct { unsigned state; } pthread_once_t;

int pthread_mutexattr_init(pthread_mutexattr_t* attr);
int pthread_mutexattr_destroy(pthread_mutexattr_t* attr);
int pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int value);
int pthread_mutexattr_getpshared(const pthread_mutexattr_t* attr, int* value);
int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int value);
int pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* value);
int pthread_mutexattr_setrobust(pthread_mutexattr_t* attr, int value);
int pthread_mutexattr_getrobust(const pthread_mutexattr_t* attr, int* value);
int pthread_mutexattr_setprotocol(pthread_mutexattr_t* attr, int value);
int pthread_mutexattr_getprotocol(const pthread_mutexattr_t* attr, int* value);

int pthread_condattr_init(pthread_condattr_t* attr);
int pthread_condattr_destroy(pthread_condattr_t* attr);
int pthread_condattr_setpshared(pthread_condattr_t* attr, int value);
int pthread_condattr_getpshared(const pthread_condattr_t* attr, int* value);

int pthread_barrierattr_init(pthread_barrierattr_t* attr);
int pthread_barrierattr_destroy(pthread_barrierattr_t* attr);
int pthread_barrierattr_setpshared(pthread_barrierattr_t* attr, int value);
int pthread_barrierattr_getpshared(const pthread_barrierattr_t* attr, int* value);

int pthread_rwlockattr_init(pthread_rwlockattr_t* attr);
int pthread_rwlockattr_destroy(pthread_rwlockattr_t* attr);
int pthread_rwlockattr_setpshared(pthread_rwlockattr_t* attr, int value);
int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t* attr, int* value);
int pthread_rwlockattr_setkind_np(pthread_rwlockattr_t* attr, int value);
int pthread_rwlockattr_getkind_np(const pthread_rwlockattr_t* attr, int* value);

int pthread_mutex_init(pthread_mutex_t* m, const pthread_mutexattr_t* attr);
int pthread_mutex_destroy(pthread_mutex_t* m);
int pthread_mutex_lock(pthread_mutex_t* m);
int pthread_mutex_timedlock(pthread_mutex_t* m, const struct timespec* deadline);
int pthread_mutex_trylock(pthread_mutex_t* m);
int pthread_mutex_unlock(pthread_mutex_t* m);
int pthread_mutex_consistent(pthread_mutex_t* m);
int pthread_cond_init(pthread_cond_t* c, const pthread_condattr_t* attr);
int pthread_cond_destroy(pthread_cond_t* c);
int pthread_cond_wait(pthread_cond_t* c, pthread_mutex_t* m);
int pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* deadline);
int pthread_cond_signal(pthread_cond_t* c);
int pthread_cond_broadcast(pthread_cond_t* c);
int pthread_spin_init(pthread_spinlock_t* lock, int pshared);
int pthread_spin_destroy(pthread_spinlock_t* lock);
int pthread_spin_lock(pthread_spinlock_t* lock);
int pthread_spin_trylock(pthread_spinlock_t* lock);
int pthread_spin_unlock(pthread_spinlock_t* lock);
int pthread_barrier_init(pthread_barrier_t* b, const pthread_barrierattr_t* attr, unsigned count);
int pthread_barrier_destroy(pthread_barrier_t* b);
int pthread_barrier_wait(pthread_barrier_t* b);
int pthread_barrier_timedwait(pthread_barrier_t* b, const struct timespec* deadline);
int pthread_rwlock_init(pthread_rwlock_t* rw, const pthread_rwlockattr_t* attr);
int pthread_rwlock_destroy(pthread_rwlock_t* rw);
int pthread_rwlock_rdlock(pthread_rwlock_t* rw);
int pthread_rwlock_wrlock(pthread_rwlock_t* rw);
int pthread_rwlock_tryrdlock(pthread_rwlock_t* rw);
int pthread_rwlock_trywrlock(pthread_rwlock_t* rw);
int pthread_rwlock_timedrdlock(pthread_rwlock_t* rw, const struct timespec* deadline);
int pthread_rwlock_timedwrlock(pthread_rwlock_t* rw, const struct timespec* deadline);
int pthread_rwlock_unlock(pthread_rwlock_t* rw);
int pthread_once(pthread_once_t* flag, void (*routine)(void));

struct __menios_cleanup {
  void (*routine)(void*);
  void* arg;
  struct __menios_cleanup* previous;
};

typedef struct {
  size_t stack_size;
  int detach_state;
} pthread_attr_t;

#define PTHREAD_CANCEL_ENABLE 0
#define PTHREAD_CANCEL_DISABLE 1
#define PTHREAD_CANCEL_DEFERRED 0
#define PTHREAD_CANCEL_ASYNCHRONOUS 1
#define PTHREAD_CANCELED ((void*)-1)
#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1

int pthread_setname_np(pthread_t thread, const char* name);
int pthread_getname_np(pthread_t thread, char* name, size_t size);
int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*routine)(void*), void* arg);
void pthread_exit(void* result) __attribute__((noreturn));
int pthread_join(pthread_t thread, void** result);
int pthread_cancel(pthread_t thread);
int pthread_setcancelstate(int state, int* old);
int pthread_setcanceltype(int type, int* old);
void pthread_testcancel(void);
int pthread_detach(pthread_t thread);
pthread_t pthread_self(void);
int pthread_equal(pthread_t left, pthread_t right);
int pthread_kill(pthread_t thread, int sig);
int pthread_sigmask(int how, const sigset_t* set, sigset_t* previous);
int pthread_key_create(pthread_key_t* key, void (*destructor)(void*));
int pthread_key_delete(pthread_key_t key);
int pthread_setspecific(pthread_key_t key, const void* value);
void* pthread_getspecific(pthread_key_t key);
void __menios_cleanup_push(struct __menios_cleanup* handler);
void __menios_cleanup_pop(int execute);

#define pthread_cleanup_push(fn, ptr) do { \
  struct __menios_cleanup __handler = { (fn), (ptr), NULL }; \
  __menios_cleanup_push(&__handler);
#define pthread_cleanup_pop(execute) __menios_cleanup_pop(execute); } while(0)

int pthread_attr_init(pthread_attr_t* attr);
int pthread_attr_destroy(pthread_attr_t* attr);
int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* state);
int pthread_attr_setdetachstate(pthread_attr_t* attr, int state);
int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* size);
int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size);

#ifdef __cplusplus
}
#endif

#endif
