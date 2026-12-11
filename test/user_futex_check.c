#include <stdio.h>
#include <signal.h>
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

static _Thread_local volatile unsigned tls_word;
static atomic_uint worker_cpu, signal_seen, leave_loop;
static unsigned leader_cpu;

static unsigned apic_id(void) {
  unsigned eax, ebx, ecx, edx;
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
  return ebx >> 24;
}

static void mark_signal(int signo) {
  atomic_store(&signal_seen, signo == SIGTERM && tls_word == 73);
}

static void* migrating_waiter(void* arg) {
  tls_word = 73;
  unsigned csr;
  __asm__ volatile("stmxcsr %0" : "=m"(csr));
  csr ^= 1u << 13;
  __asm__ volatile("ldmxcsr %0" : : "m"(csr));
  for(unsigned i = 0; !atomic_load(&leave_loop); ++i) {
    unsigned cpu = apic_id();
    if(cpu != leader_cpu) { atomic_store(&worker_cpu, cpu); }
    if(!(i % 256)) { thrd_yield(); }
  }
  long rc = futex(&word, MENIOS_FUTEX_WAIT, 9, 2000000);
  unsigned observed;
  __asm__ volatile("stmxcsr %0" : "=m"(observed));
  return rc == 0 && observed == csr && tls_word == 73 ? arg : NULL;
}

int user_cpu_check(int online) {
  if(online < 2) { return 1; }
  leader_cpu = apic_id();
  atomic_store(&worker_cpu, UINT_MAX);
  tls_word = 41;
  word = 9;
  sighandler_t previous = signal(SIGTERM, mark_signal);
  pthread_t thread;
  if(previous == SIG_ERR || pthread_create(&thread, NULL, migrating_waiter, &word)) { return 0; }
  for(unsigned i = 0; i < 20000 && atomic_load(&worker_cpu) == UINT_MAX; ++i) { thrd_yield(); }
  int ok = atomic_load(&worker_cpu) != UINT_MAX && !pthread_kill(thread, SIGTERM);
  for(unsigned i = 0; ok && i < 20000 && !atomic_load(&signal_seen); ++i) { thrd_yield(); }
  atomic_store(&leave_loop, 1);
  long woke = 0;
  for(unsigned i = 0; i < 20000 && !woke; ++i) {
    woke = futex(&word, MENIOS_FUTEX_WAKE, 1, 0);
    thrd_yield();
  }
  void* result = NULL;
  ok = !pthread_join(thread, &result) && result == &word && woke == 1 && tls_word == 41 &&
       atomic_load(&signal_seen) && ok;
  printf("VM_USER_CPU leader=%u worker=%u wake=%ld joined=%d\n", leader_cpu, atomic_load(&worker_cpu), woke, ok);
  signal(SIGTERM, previous);
  return ok;
}
