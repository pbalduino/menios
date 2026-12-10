#include <kernel/timer.h>

#ifdef MENIOS_TIMER_SELFTEST
#include <errno.h>
#include <kernel/mutex.h>
#include <kernel/serial.h>
#include <kernel/thread.h>
#include <kernel/tsc.h>

static kmutex_t measured_lock;
static kthread_t owner, waiter;

static int measure_timeout(void* unused) {
  (void)unused;
  unsigned within_budget = 0;
  serial_printf("TIMER_MUTEX requested_us=2000 tolerance_us=1000 samples=5\n");
  for(unsigned i = 0; i < 5; ++i) {
    uint64_t start = ns_from_boot();
    int result = kmutex_lock_timeout(&measured_lock,2);
    uint64_t elapsed = (ns_from_boot() - start) / 1000;
    if(result == -ETIMEDOUT && elapsed >= 2000 && elapsed <= 3000) { ++within_budget; }
    serial_printf("TIMER_MUTEX elapsed_us=%lu result=%d\n",(unsigned long)elapsed,result);
    if(!result) { kmutex_unlock(&measured_lock); break; }
  }
  serial_printf("TIMER_MUTEX within_budget=%u/5 status=%s\n",within_budget,within_budget == 5 ? "PASS" : "FAIL");
  return within_budget == 5 ? 0 : 1;
}

static int hold_mutex(void* unused) {
  (void)unused;
  ksleep(3000);
  kmutex_init(&measured_lock);
  kmutex_lock(&measured_lock);
  int result = kthread_create(&waiter,"timer-waiter",measure_timeout,NULL);
  if(!result) { result = kthread_join(&waiter); }
  kmutex_unlock(&measured_lock);
  return result;
}
#endif

void timer_selftest_start(void) {
#ifdef MENIOS_TIMER_SELFTEST
  if(kthread_create(&owner,"timer-owner",hold_mutex,NULL)) {
    serial_printf("TIMER_MUTEX failed to start owner\n");
  }
#endif
}
