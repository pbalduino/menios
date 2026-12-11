#include <errno.h>
#include <limits.h>
#include <menios/futex.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <pthread.h>
#include <stdatomic.h>
#include <threads.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned word, destination;
static long futex(unsigned* address, unsigned op, unsigned expected, uint64_t timeout) {
  return __menios_syscall6(SYS_FUTEX, (long)address, op, expected, timeout, (long)&destination, 9);
}

static void* parked(void* unused) {
  return (void*)futex(&word, MENIOS_FUTEX_WAIT, 9, MENIOS_FUTEX_FOREVER);
}

int futex_check(void) {
  word = 9;
  if(futex(&word, MENIOS_FUTEX_WAIT, 0, 0) != -EAGAIN ||
     futex(&word, MENIOS_FUTEX_WAIT, 9, 1000) != -ETIMEDOUT ||
     futex(NULL, MENIOS_FUTEX_WAKE, 1, 0) != -EFAULT ||
     futex((unsigned*)((char*)&word + 1), MENIOS_FUTEX_WAIT, 0, 0) != -EINVAL) { return 0; }
  pthread_t t;
  if(pthread_create(&t, NULL, parked, NULL)) { return 0; }
  long moved;
  do {
    thrd_yield();
    moved = futex(&word, MENIOS_FUTEX_CMP_REQUEUE, 0, 1);
  } while(!moved);
  void* result;
  return moved == 1 && !futex(&word, MENIOS_FUTEX_WAKE, 1, 0) &&
         futex(&destination, MENIOS_FUTEX_WAKE, 1, 0) == 1 && !pthread_join(t, &result) && !result;
}

static void* cancel_wait(void* unused) {
  return (void*)futex(&word, MENIOS_FUTEX_WAIT_CANCEL, 9, MENIOS_FUTEX_FOREVER);
}

int futex_lifetime_check(void) {
  word = 9;
  for(unsigned i = 0; i < 8; ++i) {
    pthread_t thread;
    if(pthread_create(&thread, NULL, cancel_wait, NULL)) { return 0; }
    long moved;
    do {
      thrd_yield();
      moved = futex(&word, MENIOS_FUTEX_CMP_REQUEUE, 0, 1);
    } while(!moved);
    if(moved != 1) { return 0; }
    unsigned char* page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if(page == MAP_FAILED) { return 0; }
    *page = i;
    pid_t child = fork();
    if(child == 0) { _exit(*page != i || munmap(page, 4096)); }
    int status;
    if(child < 0 || pthread_cancel(thread) || futex(&destination, MENIOS_FUTEX_WAKE, 1, 0)) { return 0; }
    void* result;
    if(pthread_join(thread, &result) || result != PTHREAD_CANCELED ||
       waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) ||
       *page != i || munmap(page, 4096)) { return 0; }
  }
  return 1;
}
