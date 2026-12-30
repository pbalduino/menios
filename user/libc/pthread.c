#include <menios/thread_debug.h>
#include <menios/pthread_internal.h>
#include <errno.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>

extern const unsigned char __menios_tls_image[], __menios_tls_initialized[];
extern const unsigned char __menios_tls_size[], __menios_tls_align[];
static struct pthread_context initial_context __attribute__((section(".menios.tcb")));
static int runtime_initialized;

struct pthread_context* __menios_pthread_context(void) {
  if(runtime_initialized) {
    struct pthread_context* ctx;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(ctx));
    return ctx;
  }
  // Custom entry points can omit the SDK startup object.
  long addr = __menios_syscall0(SYS_THREAD_CONTEXT);
  return addr > 0 ? (struct pthread_context*)addr : &initial_context;
}

static void cancel_thread(void) { pthread_exit(PTHREAD_CANCELED); }

static int install_context(struct pthread_context* ctx) {
  size_t size = (uintptr_t)__menios_tls_size;
  unsigned char* block = (unsigned char*)ctx - size;
  memset(block, 0, size + sizeof(*ctx));
  memcpy(block, __menios_tls_image, (uintptr_t)__menios_tls_initialized);
  ctx->self = ctx;
  return !__menios_syscall2(SYS_THREAD_SET_CONTEXT, (long)ctx, (long)cancel_thread);
}

int __menios_pthread_init(void) {
  runtime_initialized = install_context(&initial_context);
  return runtime_initialized;
}

int pthread_cancel(pthread_t thread) { return -__menios_syscall1(SYS_THREAD_CANCEL, thread); }
int pthread_setcancelstate(int state, int* old) {
  return -__menios_syscall2(SYS_THREAD_CANCELSTATE, state, (long)old);
}
int pthread_setcanceltype(int type, int* old) {
  return -__menios_syscall2(SYS_THREAD_CANCELTYPE, type, (long)old);
}
void pthread_testcancel(void) { __menios_syscall0(SYS_THREAD_TESTCANCEL); }

static void start_thread(void* (*routine)(void*), void* arg) {
  size_t size = (uintptr_t)__menios_tls_size;
  size_t alignment = (uintptr_t)__menios_tls_align;
  uintptr_t storage = (uintptr_t)__builtin_alloca(size + alignment + sizeof(struct pthread_context));
  uintptr_t tp = (storage + size + alignment - 1) & ~(uintptr_t)(alignment - 1);
  install_context((struct pthread_context*)tp);
  pthread_exit(routine(arg));
}

int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*routine)(void*), void* arg) {
  pthread_attr_t defaults;
  if(!thread || !routine) { return EINVAL; }
  if(!attr) {
    pthread_attr_init(&defaults);
    attr = &defaults;
  }
  if(attr->stack_size < PTHREAD_STACK_MIN) { return EINVAL; }
  size_t overhead = (uintptr_t)__menios_tls_size + (uintptr_t)__menios_tls_align + sizeof(struct pthread_context);
  if(attr->stack_size > SIZE_MAX - overhead) { return EAGAIN; }
  long tid = __menios_syscall5(SYS_THREAD_CREATE, (long)start_thread, (long)routine,
                               (long)arg, attr->stack_size + overhead, attr->detach_state);
  if(tid < 0) { return -tid; }
  *thread = (pthread_t)tid;
  return 0;
}

pthread_t pthread_self(void) { return __menios_syscall0(SYS_THREAD_SELF); }
int pthread_equal(pthread_t a, pthread_t b) { return a == b; }

int pthread_join(pthread_t thread, void** result) {
  long rc;
  do { rc = __menios_syscall2(SYS_THREAD_JOIN, thread, (long)result); } while(rc == -EINTR);
  return -rc;
}

int pthread_detach(pthread_t thread) { return -__menios_syscall1(SYS_THREAD_DETACH, thread); }

int pthread_kill(pthread_t thread, int signo) {
  return -__menios_syscall2(SYS_THREAD_KILL, thread, signo);
}

int pthread_sigmask(int how, const sigset_t* set, sigset_t* previous) {
  return -__menios_syscall3(SYS_SIGPROCMASK, how, (long)set, (long)previous);
}

void __menios_cleanup_push(struct __menios_cleanup* handler) {
  struct pthread_context* ctx = __menios_pthread_context();
  handler->previous = ctx->cleanup;
  ctx->cleanup = handler;
}

void __menios_cleanup_pop(int execute) {
  struct pthread_context* ctx = __menios_pthread_context();
  struct __menios_cleanup* handler = ctx->cleanup;
  ctx->cleanup = handler->previous;
  if(execute) { handler->routine(handler->arg); }
}

void pthread_exit(void* result) {
  pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
  struct pthread_context* ctx = __menios_pthread_context();
  while(ctx->cleanup) { __menios_cleanup_pop(1); }
  __menios_pthread_destroy_values(ctx);
  free(ctx->environment_value);
  __menios_syscall1(SYS_THREAD_EXIT, (long)result);
  __builtin_trap();
}

int pthread_setname_np(pthread_t t, const char* name) {
  return -__menios_syscall2(SYS_THREAD_SETNAME, t, (long)name);
}
int pthread_getname_np(pthread_t t, char* name, size_t size) {
  return -__menios_syscall3(SYS_THREAD_GETNAME, t, (long)name, size);
}
int menios_thread_list(struct menios_thread_info* threads, size_t capacity) {
  return __menios_syscall2(SYS_THREAD_LIST, (long)threads, capacity);
}
int menios_thread_trace(unsigned tid, uintptr_t* frames, size_t capacity) {
  return __menios_syscall3(SYS_THREAD_TRACE, tid, (long)frames, capacity);
}
int menios_lock_samples(struct menios_lock_sample* locks, size_t capacity) {
  return __menios_syscall2(SYS_THREAD_LOCK_SAMPLES, (long)locks, capacity);
}
