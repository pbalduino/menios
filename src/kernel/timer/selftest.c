#include <kernel/proc.h>
#include <kernel/smp_scheduler.h>
#include <kernel/timer.h>

#ifdef MENIOS_TIMER_SELFTEST
#include <assert.h>
#include <errno.h>
#include <kernel/heap.h>
#include <kernel/mutex.h>
#include <kernel/irq.h>
#include <kernel/rtc.h>
#include <kernel/serial.h>
#include <kernel/thread.h>
#include <kernel/tsc.h>

static kmutex_t measured_lock;
static kthread_t owner, waiter, load;
static volatile bool load_done;
static volatile unsigned load_iterations;

static int consume_slice(void* unused) {
  (void)unused;
  while(!load_done) { ++load_iterations; }
  return 0;
}

static int measure_samples(bool loaded, bool trace) {
  unsigned within_budget = 0;
  const char* phase = loaded ? "loaded" : "idle";
  const char* label = loaded ? "TIMER_MUTEX_LOAD" : "TIMER_MUTEX";
  if(!trace) { serial_printf("%s requested_us=2000 tolerance_us=1000 samples=5\n", label); }
  for(unsigned i = 0; i < 5; ++i) {
    unsigned before = load_iterations;
    timer_wait_trace = (struct timer_wait_trace){.task = trace ? current : NULL};
    uint64_t start = ns_from_boot();
    int result = kmutex_lock_timeout(&measured_lock, 2);
    uint64_t end = ns_from_boot();
    uint64_t elapsed_ns = end - start;
    timer_wait_trace.task = NULL;
    if(result == -ETIMEDOUT && elapsed_ns >= 2000000 && elapsed_ns <= 3000000) { ++within_budget; }
    if(trace) {
      uint64_t observed = unix_time_us();
      serial_printf("TIMER_SAMPLE phase=%s n=%u due=%lu irq=%lu ready=%lu selected=%lu switched=%lu "
                    "resumed=%lu other=%u work=%u elapsed_ns=%lu result=%d\n",
                    phase, i, current->sleep_until, timer_wait_trace.irq, timer_wait_trace.ready,
                    timer_wait_trace.selected, timer_wait_trace.switched, observed,
                    timer_wait_trace.other_dispatches, load_iterations - before, elapsed_ns, result);
    } else {
      serial_printf("TIMER_CONTROL phase=%s n=%u work=%u\n", phase, i, load_iterations - before);
      serial_printf("%s elapsed_us=%lu result=%d elapsed_ns=%lu\n", label, elapsed_ns / 1000, result, elapsed_ns);
    }
    if(!result) { kmutex_unlock(&measured_lock); break; }
  }
  if(!trace) {
    serial_printf("%s within_budget=%u/5 status=%s\n", label, within_budget, within_budget == 5 ? "PASS" : "FAIL");
  }
  return within_budget == 5 ? 0 : 1;
}

static int measure_timeout(void* unused) {
  (void)unused;
  int idle = measure_samples(false, false);
  int traced_idle = measure_samples(false, true);
  if(kthread_create(&load, "timer-load", consume_slice, NULL)) { return 1; }
  int loaded = measure_samples(true, false);
  int traced_loaded = measure_samples(true, true);
  load_done = true;
  kthread_join(&load);
  serial_log("TIMER_SAMPLE complete");
  return idle || loaded || traced_idle || traced_loaded;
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

#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/smp.h>
#include <kernel/smp_call.h>

#ifdef MENIOS_TIMER_SELFTEST
struct smp_probe {
  struct smp_call call;
  size_t observed_cpu;
  phys_addr_t frame;
  void* heap_block;
  uint64_t timestamp;
};
static DEFINE_PERCPU(uint64_t, local_probe_value) = 0x1234;
static spinlock_t probe_lock;
static unsigned probe_counter;
static void probe_cpu(void* argument) {
  struct smp_probe* probe = argument;
  probe->timestamp = read_tsc();
  probe->observed_cpu = smp_current_index();
  if(this_cpu(local_probe_value) == 0x1234) { this_cpu(local_probe_value) = 1 + probe->observed_cpu; }
  probe->frame = pmm_alloc_pages(1);
  probe->heap_block = kmalloc(probe->observed_cpu ? 16 * 1024 : 4 * 1024 * 1024);
  for(unsigned i = 0; i < 512; ++i) {
    spinlock_lock(&probe_lock);
    ++probe_counter;
    spinlock_unlock(&probe_lock);
  }
}

// This address is reserved only for the boot probe. Check availability first.
#define PROBE_VA ((virt_addr_t)0xffffd00000000000ull)
static void read_probe_mapping(void* arg) {
  *(uint64_t*)arg = *(volatile uint64_t*)PROBE_VA;
}

static bool probe_mapping_on_all(size_t count, uint64_t expected) {
  static struct smp_call call;
  static uint64_t observed;
  for(size_t i = 0; i < count; ++i) {
    if(i == 0) { read_probe_mapping(&observed); }
    else {
      if(smp_call_submit(i, &call, read_probe_mapping, &observed)) { return false; }
      uint64_t start = read_tsc();
      while(!smp_call_done(&call)) {
        if(read_tsc() - start > 2 * tsc_frequency_hz()) { panic("TLB probe stalled on CPU %zu", i); }
        asm volatile("pause");
      }
    }
    if(observed != expected) { return false; }
  }
  return true;
}

static size_t rtc_observed_cpu;
static bool probe_rtc_irq(void* unused) {
  (void)unused;
  if(!(rtc_read(0x0c) & 0x40)) { return false; }
  __atomic_store_n(&rtc_observed_cpu, smp_current_index(), __ATOMIC_RELEASE);
  return true;
}

// QEMU q35 wires the legacy RTC to GSI 8.
static void smp_test_irq_affinity(void) {
  if(smp_cpu_count() == 1) { return; }
  size_t target = smp_cpu_count() - 1;
  irq_config_t cfg = {.cpu = target};
  struct irq_handle* handle = NULL;
  rtc_observed_cpu = SIZE_MAX;
  if(irq_register(8, probe_rtc_irq, NULL, &cfg, &handle)) { return; }
  uint8_t control = rtc_read(RTC_REGISTER_B);
  (void)rtc_read(0x0c);
  rtc_write(RTC_REGISTER_B, control | 0x40);
  uint64_t start = read_tsc();
  size_t observed;
  do {
    observed = __atomic_load_n(&rtc_observed_cpu, __ATOMIC_ACQUIRE);
    if(observed != SIZE_MAX) { break; }
    asm volatile("pause");
  } while(read_tsc() - start < tsc_frequency_hz());
  rtc_write(RTC_REGISTER_B, control);
  (void)rtc_read(0x0c);
  int result = irq_unregister(handle);
  serial_printf("SMP rtc target=%zu observed=%zu status=%s\n", target, observed,
                !result && target == observed ? "PASS" : "FAIL");
}

static void smp_test_tlb(void) {
  size_t count = smp_cpu_count();
  phys_addr_t root = pmm_get_kernel_cr3();
  if(pmm_get_mapping(root, PROBE_VA, NULL, NULL, NULL)) { return; }
  phys_addr_t first = pmm_alloc_pages(1), second = pmm_alloc_pages(1);
  bool passed = false;
  if(first && second) {
    *(uint64_t*)physical_to_virtual(first) = 1;
    *(uint64_t*)physical_to_virtual(second) = 2;
    if(pmm_map_page_in_root(root, PROBE_VA, first, true, false)) {
      passed = probe_mapping_on_all(count, 1) &&
               pmm_map_page_in_root(root, PROBE_VA, second, true, false) &&
               probe_mapping_on_all(count, 2);
      if(!pmm_remove_mapping_in_root(root, PROBE_VA)) { panic("TLB probe unmap failed"); }
    }
  }
  if(first) { pmm_free_pages(first, 1); }
  if(second) { pmm_free_pages(second, 1); }
  serial_printf("SMP tlb cpus=%zu status=%s\n", count, passed ? "PASS" : "FAIL");
}

struct bench_worker {
  struct smp_call call;
  uint64_t seed, result, expected;
};

static void bench_compute(void* argument) {
  struct bench_worker* worker = argument;
  uint64_t x = worker->seed;
  for(unsigned i = 0; i < 65536; ++i) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
  }
  worker->result = x;
}

static void smp_benchmark(void) {
  size_t count = smp_cpu_count();
  struct percpu* workers = percpu_alloc(sizeof(struct bench_worker), 64);
  if(!workers) { return; }
  uint64_t start = read_tsc();
  for(size_t i = 0; i < count; ++i) {
    struct bench_worker* w = percpu_at(workers, i);
    w->seed = i + 1;
    bench_compute(w);
    w->expected = w->result;
    w->result = 0;
  }
  uint64_t serial = read_tsc() - start;
  start = read_tsc();
  bool ok = true;
  for(size_t i = 1; i < count; ++i) {
    struct bench_worker* w = percpu_at(workers, i);
    if(smp_call_submit(i, &w->call, bench_compute, w)) { ok = false; }
  }
  bench_compute(percpu_at(workers, 0));
  for(size_t i = 0; i < count; ++i) {
    struct bench_worker* w = percpu_at(workers, i);
    while(!smp_call_done(&w->call)) {
      if(read_tsc() - start > 3 * tsc_frequency_hz()) { panic("benchmark stalled on CPU %zu", i); }
      asm volatile("pause");
    }
    if(w->expected != w->result) { ok = false; }
  }
  uint64_t parallel = read_tsc() - start;
  serial_printf("SMP bench cpus=%zu serial_ticks=%lu parallel_ticks=%lu status=%s\n",
                count, serial, parallel, ok ? "PASS" : "FAIL");
  percpu_free(workers);
}

static void smp_test_calls(void) {
  struct percpu* probes = percpu_alloc(sizeof(struct smp_probe), 64);
  if(!probes) { serial_log("SMP selftest allocation failed"); return; }
  uint64_t start = read_tsc();
  heap_stats_t before = heap_get_stats();
  pmm_stats_t initial_frames, final_frames;
  pmm_get_stats(&initial_frames);
  bool passed = true;
  size_t count = smp_cpu_count();
  for(size_t i = 1; i < count; ++i) {
    struct smp_probe* p = percpu_at(probes, i);
    if(smp_call_submit(i, &p->call, probe_cpu, p)) { passed = false; }
  }
  probe_cpu(percpu_at(probes, 0));
  for(size_t i = 1; i < count; ++i) {
    struct smp_probe* p = percpu_at(probes, i);
    while(!smp_call_done(&p->call)) {
      if(read_tsc() - start > 2 * tsc_frequency_hz()) {
        // A delayed call still owns its request and result buffer.
        serial_log("SMP selftest remote call timeout");
        return;
      }
      asm volatile("pause");
    }
  }
  uint64_t end = read_tsc();
  heap_stats_t peak = heap_get_stats();
  for(size_t i = 0; i < count; ++i) {
    struct smp_probe* p = percpu_at(probes, i);
    if(per_cpu(local_probe_value, i) != i + 1) { passed = false; }
    if(!p->frame || p->observed_cpu != i || p->timestamp < start || p->timestamp > end) { passed = false; }
    for(size_t j = 0; j < i; ++j) {
      struct smp_probe* other = percpu_at(probes, j);
      if(p->frame == other->frame) { passed = false; }
    }
    if(p->frame) { pmm_free_pages(p->frame, 1); }
    if(!p->heap_block) { passed = false; }
    kfree(p->heap_block);
  }
  heap_stats_t after = heap_get_stats();
  pmm_get_stats(&final_frames);
  bool reclaimed = peak.committed_bytes > before.committed_bytes &&
                   after.committed_bytes == before.committed_bytes &&
                   (after.released_pages - before.released_pages) * PAGE_SIZE ==
                     peak.committed_bytes - before.committed_bytes &&
                   initial_frames.free_pages == final_frames.free_pages;
  serial_printf("SMP heap cpus=%zu released=%lu free_before=%zu free_after=%zu status=%s\n",
                count, after.released_pages - before.released_pages,
                initial_frames.free_pages, final_frames.free_pages, reclaimed ? "PASS" : "FAIL");
  serial_printf("SMP calls cpus=%zu increments=%u status=%s\n", count, probe_counter,
                passed && probe_counter == 512 * count ? "PASS" : "FAIL");
  percpu_free(probes);
}
#endif

void timer_selftest_start(void) {
#ifdef MENIOS_TIMER_SELFTEST
  smp_test_calls();
  smp_test_tlb();
  smp_test_irq_affinity();
  smp_benchmark();
  smp_thread_selftest_start();
  if(kthread_create(&owner,"timer-owner",hold_mutex,NULL)) {
    serial_printf("TIMER_MUTEX failed to start owner\n");
  }
#endif
}
