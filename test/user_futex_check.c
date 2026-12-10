#include <errno.h>
#include <limits.h>
#include <menios/futex.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <pthread.h>
#include <stdatomic.h>
#include <threads.h>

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
