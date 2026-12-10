#include <kernel/console.h>
#include <kernel/hpet.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/serial.h>
#include <kernel/timer.h>
#include <kernel/tsc.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>
#include <types.h>

#if defined(__APPLE__) && !defined(__x86_64__)
#include <mach/mach_time.h>
#endif

static inline void _cpuid(uint32_t eax, uint32_t ecx, uint32_t* regs) {
#ifdef __x86_64__
  __asm__ volatile("cpuid"
                  : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
                  : "a"(eax), "c"(ecx));
#else
  (void)eax;
  (void)ecx;
  regs[0] = regs[1] = regs[2] = regs[3] = 0;
#endif
}

static uint64_t boot_time_sec;
static uint64_t tick_start;
static uint64_t tsc_freq_hz;
#ifdef MENIOS_KERNEL
enum clock_source { CLOCKSOURCE_TSC, CLOCKSOURCE_HPET, CLOCKSOURCE_LAPIC, CLOCKSOURCE_PIT };
static enum clock_source source;
static uint64_t source_origin, source_base;
static unsigned clock_version, watchdog_ticks, bad_samples;
static bool monitor_hpet;
static uint64_t previous_tsc, previous_hpet;
#endif

static uint32_t cpuid_max_basic_leaf(void) {
  uint32_t regs[4];
  _cpuid(0, 0, regs);
  return regs[0];
}

bool has_invariant_tsc() {
  uint32_t regs[4];
  _cpuid(0x80000000, 0, regs);
  if(regs[0] < 0x80000007) { return false; }
  _cpuid(0x80000007, 0, regs);
  return (regs[3] & (1 << 8)) != 0;
}

uint64_t read_tsc(void) {
#ifdef __x86_64__
  uint32_t eax, edx;
  __asm__ volatile("rdtsc" : "=a"(eax), "=d"(edx));
  return ((uint64_t)edx << 32) | eax;
#else
#if defined(__APPLE__)
  static mach_timebase_info_data_t timebase = {0};
  if(timebase.denom == 0) {
    mach_timebase_info(&timebase);
  }
  uint64_t ticks = mach_absolute_time();
  return (ticks * timebase.numer) / timebase.denom;
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((uint64_t)ts.tv_sec * 1000000000ull) + (uint64_t)ts.tv_nsec;
#endif
#endif
}

static void tsc_calibrate(void) {
  uint32_t regs[4];
  uint32_t max_basic = cpuid_max_basic_leaf();
  uint64_t freq = 0;

  if(max_basic >= 0x15) {
    _cpuid(0x15, 0, regs);
    uint32_t denom = regs[0];
    uint32_t numer = regs[1];
    uint32_t ref = regs[2];

    if(denom != 0 && numer != 0) {
      if(ref != 0) {
        freq = ((uint64_t)ref * numer) / denom;
      }
    }
  }

  if(freq == 0 && max_basic >= 0x16) {
    _cpuid(0x16, 0, regs);
    uint32_t base_mhz = regs[0];
    if(base_mhz != 0) {
      freq = (uint64_t)base_mhz * 1000000ull;
    }
  }

  tsc_freq_hz = freq;
  serial_printf("tsc_calibrate: TSC frequency %llu Hz\n", (unsigned long long)tsc_freq_hz);
}

static void mul_u64(uint64_t a, uint64_t b, uint64_t* hi, uint64_t* lo) {
  __uint128_t product = (__uint128_t)a * (__uint128_t)b;
  *hi = (uint64_t)(product >> 64);
  *lo = (uint64_t)product;
}

static uint64_t div_u128_u64(uint64_t hi, uint64_t lo, uint64_t div) {
  if(hi >= div) { return UINT64_MAX; }
#ifdef __x86_64__
  uint64_t result, remainder;
  __asm__("divq %4" : "=a"(result), "=d"(remainder) : "a"(lo), "d"(hi), "rm"(div));
  return result;
#else
  return (uint64_t)((((__uint128_t)hi << 64) | lo) / div);
#endif
}

static inline uint64_t tsc_ticks_to_ns_internal(uint64_t ticks) {
  if(tsc_freq_hz == 0) {
    return ticks;
  }
  uint64_t hi, lo;
  mul_u64(ticks, 1000000000ull, &hi, &lo);
  return div_u128_u64(hi, lo, tsc_freq_hz);
}

static inline uint64_t tsc_ns_to_ticks_internal(uint64_t ns) {
  if(tsc_freq_hz == 0) {
    return ns;
  }
  uint64_t hi, lo;
  mul_u64(ns, tsc_freq_hz, &hi, &lo);
  return div_u128_u64(hi, lo, 1000000000ull);
}

void tsc_initialize(void) {
  boot_time_sec = boot_time();
  tsc_calibrate();
  tick_start = read_tsc();
}

static uint64_t raw_tsc_ns(void) {
  uint64_t ticks = read_tsc();
  return ticks >= tick_start ? tsc_ticks_to_ns_internal(ticks - tick_start) : 0;
}

#ifdef MENIOS_KERNEL
static uint64_t source_read(enum clock_source clock) {
  if(clock == CLOCKSOURCE_HPET) { return hpet_elapsed_ns(); }
  if(clock == CLOCKSOURCE_PIT) { return pit_elapsed_ns(); }
  if(clock == CLOCKSOURCE_LAPIC) { return lapic_elapsed_ns(); }
  return raw_tsc_ns();
}

static void install_source(enum clock_source next, uint64_t base) {
  __atomic_add_fetch(&clock_version,1,__ATOMIC_ACQ_REL);
  source_origin = source_read(next);
  source_base = base;
  source = next;
  __atomic_add_fetch(&clock_version,1,__ATOMIC_RELEASE);
}

void tsc_select_reference(uint64_t measured_hz, bool hpet_ready) {
  uint64_t reported = tsc_freq_hz;
  uint64_t delta = reported > measured_hz ? reported - measured_hz : measured_hz - reported;
  bool disagrees = reported && measured_hz && delta > reported / 50;
  bool unreliable = !has_invariant_tsc() || disagrees || (!reported && !measured_hz);
  if(!reported || disagrees) { tsc_freq_hz = measured_hz; }
  enum clock_source next = CLOCKSOURCE_TSC;
  if(unreliable && hpet_ready) { next = CLOCKSOURCE_HPET; }
  else if(unreliable && lapic_use_as_clock()) { next = CLOCKSOURCE_LAPIC; }
  else if(unreliable && !tsc_freq_hz && pit_use_as_clock()) { next = CLOCKSOURCE_PIT; }
  install_source(next,tsc_freq_hz ? raw_tsc_ns() : 0);
  monitor_hpet = hpet_ready && tsc_freq_hz;
  previous_hpet = hpet_ready ? hpet_elapsed_ns() : 0;
  previous_tsc = raw_tsc_ns();
  serial_printf("timer: clock=%s TSC=%lu Hz measured=%lu Hz\n",
                (const char*[]){"TSC","HPET","LAPIC","PIT"}[next],
                (unsigned long)tsc_freq_hz, (unsigned long)measured_hz);
}

// Compare independent counters infrequently. Consecutive bad intervals filter
// delayed MMIO reads. Publish a new origin at the old clock's current time.
static void compare_clocks(uint64_t tsc, uint64_t hpet) {
  uint64_t dt = tsc >= previous_tsc ? tsc - previous_tsc : 0;
  uint64_t dh = hpet >= previous_hpet ? hpet - previous_hpet : 0;
  previous_tsc = tsc;
  previous_hpet = hpet;
  uint64_t error = dt > dh ? dt - dh : dh - dt;
  bool hpet_stalled = !dh && dt;
  if(!hpet_stalled && (source != CLOCKSOURCE_TSC || !dh || error <= dh/50)) {
    bad_samples = 0;
    return;
  }
  if(++bad_samples < 3) { return; }
  bad_samples = 0;
  uint64_t base = (uint64_t)ns_from_boot();
  if(hpet_stalled) {
    monitor_hpet = false;
    if(source == CLOCKSOURCE_HPET) {
      install_source(lapic_use_as_clock() ? CLOCKSOURCE_LAPIC : CLOCKSOURCE_TSC,base);
    }
  } else { install_source(CLOCKSOURCE_HPET,base); }
}

void timer_check_clocksource(void) {
  if(!monitor_hpet || ++watchdog_ticks < 256) { return; }
  watchdog_ticks = 0;
  compare_clocks(raw_tsc_ns(), hpet_elapsed_ns());
}
#endif

void tsc_override_calibration(uint64_t frequency_hz, uint64_t boot_seconds) {
  tsc_freq_hz = frequency_hz;
  boot_time_sec = boot_seconds;
  tick_start = read_tsc();
}

uint64_t tsc_ticks_to_ns(uint64_t ticks) {
  return tsc_ticks_to_ns_internal(ticks);
}

uint64_t tsc_ns_to_ticks(uint64_t ns) {
  return tsc_ns_to_ticks_internal(ns);
}

uint64_t tsc_frequency_hz(void) {
  return tsc_freq_hz;
}

uint64_t clocksource_resolution_ns(void) {
  uint64_t hz = tsc_freq_hz;
#ifdef MENIOS_KERNEL
  if(source == CLOCKSOURCE_HPET) { return hpet_resolution_ns(); }
  if(source == CLOCKSOURCE_LAPIC) { hz = lapic_clock_hz(); }
  if(source == CLOCKSOURCE_PIT) { hz = PIT_INPUT_HZ; }
#endif
  return hz ? 1 + 999999999ull / hz : 1;
}

useconds_t unix_time_us() {
  return boot_time_sec * 1000000ull + (uint64_t)ns_from_boot() / 1000;
}

useconds_t ns_from_boot() {
#ifdef MENIOS_KERNEL
  for(;;) {
    unsigned version = __atomic_load_n(&clock_version,__ATOMIC_ACQUIRE);
    uint64_t origin = source_origin, base = source_base;
    uint64_t reading = source_read(source);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if(!(version & 1) && version == __atomic_load_n(&clock_version,__ATOMIC_RELAXED)) {
      return base + (reading >= origin ? reading - origin : 0);
    }
  }
#else
  return raw_tsc_ns();
#endif
}
