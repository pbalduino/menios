// Exercise the private registry handoff while the public dlopen API is under development.
#include <menios/rtld.h>
#include <pthread.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/wait.h>

typedef void (*hook)(void);
extern void __real___menios_init_dynamic_libc(int,char**,char**,hook,hook,const struct menios_rtld*);
extern void* __tls_get_addr(const struct menios_tls_index*);
static struct menios_rtld* registry;
static struct menios_tls_index tls_index;
static pthread_barrier_t barrier;

void __wrap___menios_init_dynamic_libc(int argc, char** argv, char** envp, hook init, hook fini,
                                       struct menios_rtld* runtime) {
  registry = runtime;
  __real___menios_init_dynamic_libc(argc,argv,envp,init,fini,runtime);
}

static void* check(void* before_registration) {
  if(before_registration) { pthread_barrier_wait(&barrier); }
  unsigned char* block = __tls_get_addr(&tls_index);
  if(((uintptr_t)block & 63) != 3 || block[0] != 71 || block[1]) { return (void*)1; }
  block[0] = 82;
  return block == __tls_get_addr(&tls_index) && block[0] == 82 ? NULL : (void*)1;
}

int check_late_tls(void) {
  static const unsigned char initial = 71;
  pthread_t early, late;
  if(pthread_barrier_init(&barrier,NULL,2) || pthread_create(&early,NULL,check,&barrier)) { return 0; }
  unsigned slot = registry->generation;
  registry->modules[slot] = (struct menios_tls_module){&initial,1,16,64,3,0};
  tls_index.module = slot+1;
  __atomic_store_n(&registry->generation,slot+1,__ATOMIC_RELEASE);
  pthread_barrier_wait(&barrier);
  if(pthread_create(&late,NULL,check,NULL) || check(NULL)) { return 0; }
  void* result;
  if(pthread_join(early,&result) || result || pthread_join(late,&result) || result) { return 0; }
  pthread_barrier_destroy(&barrier);
  pid_t child = fork();
  if(child == 0) {
    // Force a failing first-use mmap in the child; the ABI cannot return errno.
    registry->modules[slot+1] = (struct menios_tls_module){NULL,0,SIZE_MAX/2,1,0,0};
    ++tls_index.module;
    __atomic_store_n(&registry->generation,slot+2,__ATOMIC_RELEASE);
    __tls_get_addr(&tls_index);
    _exit(1);
  }
  int status;
  return child > 0 && waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==127;
}
