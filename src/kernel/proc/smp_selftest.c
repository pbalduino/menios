#include <kernel/arch/x86_64/apic.h>
#include <kernel/percpu.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <kernel/smp.h>
#include <kernel/thread.h>
#include <kernel/signal.h>
#include <errno.h>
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

enum mutex_case { HANDOFF, INTERRUPT, EXPIRE };
struct chain_trial {
  kmutex_t first, second;
  kthread_t low, middle, high, competitor;
  enum mutex_case mode;
  unsigned locked, release, competing, inherited;
  int high_result;
};

static int low_owner(void* arg) {
  struct chain_trial* t = arg;
  if(kmutex_lock(&t->first)) { return 1; }
  __atomic_store_n(&t->locked, 1, __ATOMIC_RELEASE);
  uint64_t start = read_tsc();
  while(!__atomic_load_n(&t->release, __ATOMIC_ACQUIRE) && read_tsc() - start < 3 * tsc_frequency_hz()) {
    if(__atomic_load_n(&current->priority, __ATOMIC_ACQUIRE) == PROC_PRIO_REALTIME &&
       __atomic_load_n(&t->competing, __ATOMIC_ACQUIRE)) {
      __atomic_store_n(&t->inherited, 1, __ATOMIC_RELEASE);
    }
    asm volatile("pause");
  }
  int rc = kmutex_unlock(&t->first);
  return rc || __atomic_load_n(&current->priority, __ATOMIC_ACQUIRE) != PROC_PRIO_LOW;
}

static int compete_for_cpu(void* arg) {
  struct chain_trial* t = arg;
  uint64_t start = read_tsc();
  __atomic_store_n(&t->competing, 1, __ATOMIC_RELEASE);
  while(!__atomic_load_n(&t->inherited, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&t->release, __ATOMIC_ACQUIRE) && read_tsc()-start < 2*tsc_frequency_hz()) {
    asm volatile("pause");
  }
  return !__atomic_load_n(&t->inherited, __ATOMIC_ACQUIRE);
}

static int middle_owner(void* arg) {
  struct chain_trial* t = arg;
  if(kmutex_lock(&t->second) || kmutex_lock(&t->first)) { return 1; }
  return kmutex_unlock(&t->first) || kmutex_unlock(&t->second);
}

static int high_waiter(void* arg) {
  struct chain_trial* t = arg;
  int rc = t->mode == EXPIRE ? kmutex_lock_timeout(&t->second, 80) : kmutex_lock_interruptible(&t->second);
  t->high_result = rc;
  if(!rc) {
    if(t->second.owner != current || kmutex_unlock(&t->second)) { return 1; }
  }
  return rc != (t->mode == EXPIRE ? -ETIMEDOUT : t->mode == INTERRUPT ? -EINTR : 0);
}

static bool wait_priority(proc_info_p task, uint8_t priority) {
  uint64_t start = read_tsc();
  while(__atomic_load_n(&task->priority, __ATOMIC_ACQUIRE) != priority) {
    if(read_tsc() - start > tsc_frequency_hz()) { return false; }
    ksleep(1);
  }
  return true;
}

static bool test_chain(enum mutex_case mode) {
  struct chain_trial t = {.mode = mode};
  size_t cpu = smp_cpu_count() > 2 ? 2 : 1;
  if(kthread_create_on(&t.low, 1, PROC_PRIO_LOW, "mutex-low", low_owner, &t)) { return false; }
  uint64_t start = read_tsc();
  while(!__atomic_load_n(&t.locked, __ATOMIC_ACQUIRE) && read_tsc() - start < tsc_frequency_hz()) { ksleep(1); }
  bool middle = t.locked && !kthread_create(&t.middle, "mutex-middle", middle_owner, &t);
  bool competitor = middle && wait_priority(t.low.proc, PROC_PRIO_NORMAL) &&
                    !kthread_create_on(&t.competitor, 1, PROC_PRIO_HIGH, "mutex-load", compete_for_cpu, &t);
  start = read_tsc();
  while(competitor && !__atomic_load_n(&t.competing, __ATOMIC_ACQUIRE) && read_tsc()-start < tsc_frequency_hz()) {
    ksleep(1);
  }
  bool high = competitor && !kthread_create_on(&t.high, cpu, PROC_PRIO_REALTIME, "mutex-high", high_waiter, &t);
  start = read_tsc();
  while(high && !__atomic_load_n(&t.inherited, __ATOMIC_ACQUIRE) && read_tsc()-start < tsc_frequency_hz()) {
    ksleep(1);
  }
  bool ok = high && __atomic_load_n(&t.inherited, __ATOMIC_ACQUIRE);
  if(high && mode == INTERRUPT) {
    uint64_t flags = interrupts_save_disable();
    proc_signal_send(t.high.proc, SIGTERM);
    interrupts_restore(flags);
  }
  if(high && mode != HANDOFF) {
    ok = !kthread_join(&t.high) && ok;
    ok = wait_priority(t.low.proc, PROC_PRIO_NORMAL) && ok;
  }
  __atomic_store_n(&t.release, 1, __ATOMIC_RELEASE);
  if(high && mode == HANDOFF) { ok = !kthread_join(&t.high) && ok; }
  if(competitor) { ok = !kthread_join(&t.competitor) && ok; }
  if(middle) { ok = !kthread_join(&t.middle) && ok; }
  ok = !kthread_join(&t.low) && ok;
  ok = ok && !t.first.owner && !t.second.owner && !t.first.stats.waiters && !t.second.stats.waiters;
  serial_printf("SMP mutex mode=%d low_cpu=1 middle_cpu=0 high_cpu=%zu result=%d status=%s\n",
                mode, cpu, t.high_result, ok ? "PASS" : "FAIL");
  return ok;
}

struct timed_trial {
  kthread_t waiter;
  kmutex_t mutex;
  uint64_t elapsed_ns;
  int result;
};

static int timed_waiter(void* arg) {
  struct timed_trial* t = arg;
  uint64_t start = read_tsc();
  t->result = kmutex_lock_timeout(&t->mutex, 2);
  t->elapsed_ns = tsc_ticks_to_ns(read_tsc() - start);
  if(!t->result) { return t->mutex.owner != current || kmutex_unlock(&t->mutex); }
  return t->result != -ETIMEDOUT;
}

static bool race_timeout(unsigned sample) {
  struct timed_trial t = {0};
  if(kmutex_lock(&t.mutex)) { return false; }
  if(kthread_create_on(&t.waiter, 1, PROC_PRIO_HIGH, "timed-ap", timed_waiter, &t)) {
    kmutex_unlock(&t.mutex);
    return false;
  }
  uint64_t start = read_tsc();
  // The incoming service IPI can preempt this owner and park the waiter.
  kmutex_stats_t stats;
  do {
    kmutex_get_stats(&t.mutex, &stats);
  } while(!stats.contentions && read_tsc() - start < tsc_frequency_hz());
  uint64_t due = t.waiter.proc->sleep_until;
  // Release early, on the boundary, and just after expiry.
  if(sample && due >= 100) {
    uint64_t release_at = due - (sample == 1 ? 100 : 0) + (sample > 2 ? 100 : 0);
    while((uint64_t)unix_time_us() < release_at) { asm volatile("pause"); }
  }
  uint64_t release = unix_time_us();
  int unlocked = kmutex_unlock(&t.mutex);
  int joined = kthread_join(&t.waiter);
  bool ok = !unlocked && !joined && stats.contentions == 1 && !t.mutex.owner && !t.mutex.stats.waiters &&
            current->priority == current->base_priority &&
            t.mutex.stats.timeouts == (unsigned)(t.result == -ETIMEDOUT) &&
            (release < due || t.result == -ETIMEDOUT);
  serial_printf("SMP mutex race=%u elapsed_us=%lu result=%d status=%s elapsed_ns=%lu\n",
                sample, t.elapsed_ns / 1000, t.result, ok ? "PASS" : "FAIL", t.elapsed_ns);
  return ok;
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
  if(ok) {
    bool handoff = test_chain(HANDOFF);
    bool signal = test_chain(INTERRUPT);
    bool expired = test_chain(EXPIRE);
    ok = handoff && signal && expired;
    for(unsigned i = 0; i < 5; ++i) { ok = race_timeout(i) && ok; }
    serial_printf("SMP mutex chain status=%s\n", ok ? "PASS" : "FAIL");
  }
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
