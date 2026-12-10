#include <kernel/arch/x86_64/apic.h>
#include <kernel/percpu.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <kernel/smp.h>
#include <kernel/thread.h>
#include <kernel/tsc.h>

#ifdef MENIOS_TIMER_SELFTEST
static kthread_t controller, spinner, high, mobile;
static unsigned entered, release_spinner, destructions;
static ktls_key_t key;

static void count_destructor(void* binding) {
  if(binding == &spinner || binding == &high || binding == &mobile) {
    __atomic_add_fetch(&destructions, 1, __ATOMIC_RELAXED);
  }
}

static int spin_on_ap(void* unused) {
  if(smp_current_index() != 1 || current != spinner.proc || ktls_get(key) ||
     ktls_set(key, &spinner)) { return 1; }
  __atomic_store_n(&entered, 1, __ATOMIC_RELEASE);
  // A second task must run on this same CPU while the first consumes its slice.
  uint64_t start = read_tsc();
  while(!__atomic_load_n(&release_spinner, __ATOMIC_ACQUIRE)) {
    if(read_tsc() - start > 2 * tsc_frequency_hz()) { return 2; }
    asm volatile("pause");
  }
  return ktls_get(key) == &spinner && current->dispatch_count > 1 ? 0 : 3;
}

static int wake_spinner(void* unused) {
  if(smp_current_index() != 1 || current != high.proc || ktls_get(key) || ktls_set(key, &high)) { return 4; }
  __atomic_store_n(&release_spinner, 1, __ATOMIC_RELEASE);
  ksleep(2);
  return ktls_get(key) == &high ? 0 : 5;
}

static int unbound_worker(void* unused) {
  if(!smp_current_index() || current != mobile.proc || ktls_get(key) || ktls_set(key, &mobile)) { return 6; }
  for(unsigned i = 0; i < 8; ++i) { kthread_yield(); }
  return ktls_get(key) == &mobile && current->dispatch_count >= 9 ? 0 : 7;
}

static int validate_threads(void* unused) {
  bool ok = !ktls_alloc(&key, count_destructor) && !ktls_set(key, &controller);
  int a = -1, b = -1, c = -1;
  if(ok && !kthread_create_on(&spinner, 1, PROC_PRIO_LOW, "smp-spinner", spin_on_ap, NULL)) {
    uint64_t start = read_tsc();
    while(!__atomic_load_n(&entered, __ATOMIC_ACQUIRE) && read_tsc() - start < tsc_frequency_hz()) { ksleep(1); }
    if(!kthread_create_on(&high, 1, PROC_PRIO_HIGH, "smp-waker", wake_spinner, NULL)) {
      b = kthread_join(&high);
    }
    a = kthread_join(&spinner);
    if(!kthread_create_on(&mobile, KTHREAD_CPU_ANY, PROC_PRIO_NORMAL, "smp-mobile", unbound_worker, NULL)) {
      c = kthread_join(&mobile);
    }
  }
  ok = ok && ktls_get(key) == &controller && !ktls_set(key, NULL) && !ktls_free(key);
  unsigned n = __atomic_load_n(&destructions, __ATOMIC_ACQUIRE);
  ok = ok && !a && !b && !c && n == 3;
  serial_printf("SMP threads spinner=%d high=%d mobile=%d destructors=%u status=%s\n",
                a, b, c, n, ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
#endif

void smp_thread_selftest_start(void) {
#ifdef MENIOS_TIMER_SELFTEST
  if(smp_cpu_count() > 1 && kthread_create(&controller, "smp-check", validate_threads, NULL)) {
    serial_log("SMP thread test failed to start");
  }
#endif
}
