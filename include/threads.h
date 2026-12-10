#ifndef MENIOS_THREADS_H
#define MENIOS_THREADS_H
#include <pthread.h>
#include <time.h>

#if !defined(__cplusplus) && __STDC_VERSION__ < 202311L
#define thread_local _Thread_local
#endif
#define TSS_DTOR_ITERATIONS PTHREAD_DESTRUCTOR_ITERATIONS
#define ONCE_FLAG_INIT { 0 }
typedef pthread_t thrd_t;
typedef pthread_key_t tss_t;
typedef void (*tss_dtor_t)(void*);
typedef int (*thrd_start_t)(void*);
typedef struct { unsigned state; } once_flag;
typedef struct { void* owner; unsigned depth; int type; } mtx_t;
struct __menios_cnd_waiter;
typedef struct { unsigned lock; struct __menios_cnd_waiter* waiters; } cnd_t;
enum { thrd_success, thrd_busy, thrd_error, thrd_nomem, thrd_timedout };
enum { mtx_plain = 0, mtx_recursive = 1, mtx_timed = 2 };

#ifdef __cplusplus
extern "C" {
#endif
int thrd_create(thrd_t* thread, thrd_start_t func, void* arg);
int thrd_join(thrd_t thread, int* result);
int thrd_detach(thrd_t thread);
void thrd_exit(int result) __attribute__((noreturn));
thrd_t thrd_current(void);
int thrd_equal(thrd_t a, thrd_t b);
void thrd_yield(void);
int thrd_sleep(const struct timespec* duration, struct timespec* remaining);
void call_once(once_flag* flag, void (*func)(void));
int tss_create(tss_t* key, tss_dtor_t destructor);
void tss_delete(tss_t key);
void* tss_get(tss_t key);
int tss_set(tss_t key, void* value);
int mtx_init(mtx_t* mutex, int type);
int mtx_lock(mtx_t* mutex);
int mtx_trylock(mtx_t* mutex);
int mtx_timedlock(mtx_t* mutex, const struct timespec* deadline);
int mtx_unlock(mtx_t* mutex);
void mtx_destroy(mtx_t* mutex);
int cnd_init(cnd_t* cond);
int cnd_signal(cnd_t* cond);
int cnd_broadcast(cnd_t* cond);
int cnd_wait(cnd_t* cond, mtx_t* mutex);
int cnd_timedwait(cnd_t* cond, mtx_t* mutex, const struct timespec* deadline);
void cnd_destroy(cnd_t* cond);
#ifdef __cplusplus
}
#endif
#endif
