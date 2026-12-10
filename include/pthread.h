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
