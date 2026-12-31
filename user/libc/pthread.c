#include <menios/thread_debug.h>
#include <menios/pthread_internal.h>
#include <errno.h>
#include <menios/rtld.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>

#ifdef MENIOS_SHARED_LIBC
// Shared libc starts exclusively through the interpreter handoff.
#define __menios_tls_size 0
#define __menios_tls_initialized 0
#define __menios_tls_align 16
#define __menios_tls_image ((const unsigned char*)"")
#else
extern const unsigned char __menios_tls_image[], __menios_tls_initialized[];
extern const unsigned char __menios_tls_size[], __menios_tls_align[];
#endif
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

// The static linker reserves space before initial_context. Interpreted
// processes get the same FS:0 ABI plus a per-thread dynamic thread vector.
static const struct menios_rtld* registry;
struct dynamic_context {
  struct pthread_context thread;
  void* blocks[MENIOS_TLS_MODULES];
  void* main_storage;
  size_t main_length;
};

static size_t tls_size(void) { return registry ? registry->prefix : (uintptr_t)__menios_tls_size; }
static size_t tls_alignment(void) { return registry ? registry->alignment : (uintptr_t)__menios_tls_align; }
static size_t context_size(void) {
  return registry ? sizeof(struct dynamic_context) : sizeof(struct pthread_context);
}

static long allocate_tls(size_t size) {
  return __menios_syscall6(SYS_MMAP, 0, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

static int install_context(struct pthread_context* ctx) {
  size_t size = tls_size();
  unsigned char* block = (unsigned char*)ctx - size;
  memset(block, 0, size + context_size());
  if(registry) {
    struct dynamic_context* dynamic = (struct dynamic_context*)ctx;
    unsigned count = __atomic_load_n(&registry->generation, __ATOMIC_ACQUIRE);
    for(unsigned i=0; i<count; ++i) {
      const struct menios_tls_module* m = &registry->modules[i];
      if(!m->tp_distance) { continue; }
      unsigned char* address = (unsigned char*)ctx - m->tp_distance;
      if(m->initialized) { memcpy(address, m->image, m->initialized); }
      dynamic->blocks[i] = address;
    }
  } else {
    memcpy(block, __menios_tls_image, (uintptr_t)__menios_tls_initialized);
  }
  ctx->self = ctx;
  return !__menios_syscall2(SYS_THREAD_SET_CONTEXT, (long)ctx, (long)cancel_thread);
}

static struct pthread_context* aligned_context(uintptr_t storage) {
  return (void*)((storage + tls_size() + tls_alignment()-1) & ~(tls_alignment()-1));
}

int __menios_pthread_init(void) {
  if(registry) { return runtime_initialized; }
  runtime_initialized = install_context(&initial_context);
  return runtime_initialized;
}

int __menios_pthread_dynamic_init(const struct menios_rtld* runtime) {
  registry = runtime;
  size_t length = tls_size() + tls_alignment() + context_size();
  long storage = allocate_tls(length);
  if(storage < 0) { return 0; }
  struct dynamic_context* main = (void*)aligned_context(storage);
  runtime_initialized = install_context(&main->thread);
  if(runtime_initialized) { main->main_storage=(void*)storage; main->main_length=length; }
  if(!runtime_initialized) { __menios_syscall2(SYS_MUNMAP, storage, length); }
  return runtime_initialized;
}

void* __tls_get_addr(const struct menios_tls_index* index) {
  if(!registry || !index->module ||
     index->module > __atomic_load_n(&registry->generation, __ATOMIC_ACQUIRE)) { _exit(127); }
  unsigned slot = index->module-1;
  const struct menios_tls_module* m = &registry->modules[slot];
  if(index->offset >= m->size) { _exit(127); }
  struct dynamic_context* ctx = (void*)__menios_pthread_context();
  void* block = __atomic_load_n(&ctx->blocks[slot], __ATOMIC_ACQUIRE);
  if(!block) {
    // Page-aligned anonymous storage also supplies the ABI-required zero fill.
    size_t length = m->size + m->residue;
    long base = allocate_tls(length);
    if(base < 0) { _exit(127); }
    void* address = (void*)(base + m->residue);
    if(m->initialized) { memcpy(address, m->image, m->initialized); }
    if(__atomic_compare_exchange_n(&ctx->blocks[slot], &block, address, 0,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { block = address; }
    else { __menios_syscall2(SYS_MUNMAP, base, length); }
  }
  return (unsigned char*)block + index->offset;
}

static void release_dynamic_blocks(struct pthread_context* thread) {
  if(!registry) { return; }
  struct dynamic_context* ctx = (void*)thread;
  unsigned count = __atomic_load_n(&registry->generation, __ATOMIC_ACQUIRE);
  for(unsigned i=0; i<count; ++i) {
    const struct menios_tls_module* m = &registry->modules[i];
    if(!m->tp_distance && ctx->blocks[i]) {
      __menios_syscall2(SYS_MUNMAP, (long)ctx->blocks[i]-m->residue, m->size+m->residue);
    }
  }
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
  uintptr_t storage = (uintptr_t)__builtin_alloca(tls_size() + tls_alignment() + context_size());
  if(!install_context(aligned_context(storage))) {
    __menios_syscall1(SYS_THREAD_EXIT, (long)PTHREAD_CANCELED);
    __builtin_unreachable();
  }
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
  size_t overhead = tls_size() + tls_alignment() + context_size();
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
  if(registry) {
    sigset_t all = ~(sigset_t)0;
    pthread_sigmask(SIG_BLOCK,&all,NULL);
    struct dynamic_context* dynamic = (void*)ctx;
    release_dynamic_blocks(ctx);
    if(dynamic->main_storage) {
      __menios_syscall2(SYS_MUNMAP,(long)dynamic->main_storage,dynamic->main_length);
    }
  }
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
