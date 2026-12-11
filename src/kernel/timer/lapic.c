#include <kernel/smp_scheduler.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/hpet.h>
#include <kernel/kernel.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>

#define TIMER_VECTOR 0x20
#define CALIBRATION_NS 10000000ull
#define PIT_COUNT 11932u
#define HEARTBEAT_US 4000u

static uint64_t lapic_hz;
static uint32_t heartbeat_count;
static bool one_shot, pit_events, hpet_events, lapic_clock, pit_clock;
static uint16_t last_pit;
static uint64_t pit_ticks;
static uint64_t extended_ticks;
static uint32_t last_count;

static void pit_program(uint8_t command, uint16_t count) {
  outb(0x43,command);
  outb(0x40,(uint8_t)count);
  outb(0x40,(uint8_t)(count >> 8));
}

static bool start_pit_events(void) {
  if(!pit_events) {
    if(!apic_route_isa_timer(TIMER_VECTOR)) { return false; }
    pit_program(0x34,(uint16_t)(PIT_INPUT_HZ * (uint64_t)HEARTBEAT_US / 1000000));
    pit_events = true;
  }
  return true;
}

static uint16_t pit_counter2(void) {
  outb(0x43,0x80);
  uint16_t low = inb(0x42);
  return low | (uint16_t)inb(0x42) << 8;
}

bool pit_use_as_clock(void) {
  // Channel 2 is independent of channel 0's clock events.
  uint8_t saved = inb(0x61);
  outb(0x61,saved & ~3u);
  outb(0x43,0xb4);
  outb(0x42,0);
  outb(0x42,0);
  outb(0x61,(saved & ~2u) | 1);
  last_pit = pit_counter2();
  for(unsigned i=0; i<10000; ++i) {
    if(pit_counter2() != last_pit) { pit_clock = true; return true; }
  }
  outb(0x61,saved);
  return false;
}

uint64_t pit_elapsed_ns(void) {
  uint64_t flags = interrupts_save_disable();
  uint16_t count = pit_counter2();
  pit_ticks += (uint16_t)(last_pit - count);
  last_pit = count;
  uint64_t ticks = pit_ticks;
  interrupts_restore(flags);
  return ticks/PIT_INPUT_HZ * 1000000000 + ticks%PIT_INPUT_HZ * 1000000000/PIT_INPUT_HZ;
}

bool lapic_use_as_clock(void) {
  if(!lapic_hz || !start_pit_events()) { return false; }
  // A long-running counter can now measure time independently of PIT IRQs.
  write_lapic(LAPIC_TIMER_LVT,TIMER_VECTOR | (1u<<16) | (1u<<17));
  write_lapic(LAPIC_TIMER_INIT,UINT32_MAX);
  last_count = read_lapic(LAPIC_TIMER_CURR);
  extended_ticks = 0;
  lapic_clock = true;
  return true;
}

uint64_t lapic_clock_hz(void) { return lapic_hz; }

uint64_t lapic_elapsed_ns(void) {
  uint64_t flags = interrupts_save_disable();
  uint32_t count = read_lapic(LAPIC_TIMER_CURR);
  uint64_t delta = last_count >= count ? last_count - count : (uint64_t)last_count + UINT32_MAX - count;
  extended_ticks += delta;
  last_count = count;
  uint64_t ticks = extended_ticks;
  interrupts_restore(flags);
  return ticks / lapic_hz * 1000000000 + ticks % lapic_hz * 1000000000 / lapic_hz;
}


// PIT channel 2 supplies an independent reference on machines without an HPET.
// Mode 0 raises OUT2 on terminal count. Channel 0 and IRQ0 are untouched.
static uint64_t pit_reference(void) {
  uint8_t saved = inb(0x61);
  outb(0x61,saved & ~3u);
  outb(0x43,0xb0);
  outb(0x42,(uint8_t)PIT_COUNT);
  outb(0x42,PIT_COUNT >> 8);
  outb(0x61,(saved & ~2u) | 1);
  bool expired = false;
  for(unsigned i=0; i<1000000; ++i) {
    if(inb(0x61) & 0x20) { expired = true; break; }
  }
  outb(0x61,saved);
  return expired ? (uint64_t)PIT_COUNT * 1000000000 / PIT_INPUT_HZ : 0;
}

static uint64_t reference_interval(bool hpet) {
  if(hpet) {
    uint64_t start = hpet_elapsed_ns();
    for(unsigned i=0; i<2000000; ++i) {
      uint64_t elapsed = hpet_elapsed_ns() - start;
      if(elapsed >= CALIBRATION_NS) { return elapsed; }
    }
    return 0;
  }
  return pit_reference();
}

struct calibration { uint64_t lapic, tsc; };

static struct calibration measure(bool hpet) {
  write_lapic(LAPIC_TIMER_INIT,UINT32_MAX);
  uint32_t begin = read_lapic(LAPIC_TIMER_CURR);
  uint64_t start = read_tsc();
  uint64_t elapsed = reference_interval(hpet);
  uint64_t ticks = read_tsc() - start;
  uint32_t counts = begin - read_lapic(LAPIC_TIMER_CURR);
  if(!elapsed) { return (struct calibration){0}; }
  return (struct calibration){
    .lapic = (uint64_t)counts * 1000000000 / elapsed,
    .tsc = ticks <= UINT64_MAX / 1000000000 ? ticks * 1000000000 / elapsed : 0
  };
}

uint64_t lapic_timer_initialize(bool* hpet_ready) {
  write_lapic(LAPIC_SVR,read_lapic(LAPIC_SVR) | 0x100);
  write_lapic(LAPIC_TIMER_DIV,DIV_BY_8);
  write_lapic(LAPIC_TIMER_LVT,TIMER_VECTOR | (1u<<16));
  struct calibration samples[3];
  for(unsigned i = 0; i < 3; ++i) {
    samples[i] = measure(*hpet_ready);
    if(!samples[i].tsc && *hpet_ready) {
      *hpet_ready = false;
      samples[i] = measure(false);
    }
  }
  // Keep the median pair so a host scheduling pause around one sample
  // cannot distort the reload value and TSC scale for the entire boot.
  for(unsigned i = 1; i < 3; ++i) {
    for(unsigned j = i; j && samples[j].tsc < samples[j-1].tsc; --j) {
      struct calibration swap = samples[j-1];
      samples[j-1] = samples[j];
      samples[j] = swap;
    }
  }
  struct calibration ref = samples[1].tsc ? samples[1] : samples[2];
  lapic_hz = ref.lapic;
  const char* name = *hpet_ready ? "HPET" : "PIT";
  if(!lapic_hz && has_invariant_tsc() && tsc_frequency_hz()) {
    write_lapic(LAPIC_TIMER_INIT,UINT32_MAX);
    uint32_t begin = read_lapic(LAPIC_TIMER_CURR);
    uint64_t start = read_tsc(), duration = tsc_ns_to_ticks(CALIBRATION_NS);
    uint64_t ticks = 0;
    for(unsigned i = 0; i < 2000000 && ticks < duration; ++i) { ticks = read_tsc()-start; }
    uint64_t elapsed = tsc_ticks_to_ns(ticks);
    if(ticks >= duration && elapsed) {
      lapic_hz = (uint64_t)(begin-read_lapic(LAPIC_TIMER_CURR))*1000000000/elapsed;
      name = "TSC";
    }
  }
  heartbeat_count = lapic_hz ? (uint32_t)(lapic_hz * HEARTBEAT_US / 1000000) : 10000000;
  if(!heartbeat_count) { heartbeat_count = 1; }
  write_lapic(LAPIC_TIMER_LVT,TIMER_VECTOR | (1u<<17));
  write_lapic(LAPIC_TIMER_INIT,heartbeat_count);
  if(!lapic_hz && *hpet_ready) { hpet_events = hpet_start_events(TIMER_VECTOR,HEARTBEAT_US); }
  if(!lapic_hz && (hpet_events || start_pit_events())) {
    write_lapic(LAPIC_TIMER_LVT,TIMER_VECTOR | (1u<<16));
  }
  serial_printf("timer: LAPIC %lu Hz reference=%s reload=%u\n",
                (unsigned long)lapic_hz,name,heartbeat_count);
  return ref.tsc;
}

void lapic_timer_deadline_us(uint64_t delay_us) {
  if(delay_us >= HEARTBEAT_US) { return; }
  if(hpet_events) {
    if(hpet_arm_event(delay_us,true)) { return; }
    hpet_events = false;
    start_pit_events();
  }
  if(!pit_events && !lapic_hz) { return; }
  if(pit_events) {
    uint16_t count = (uint16_t)((delay_us * PIT_INPUT_HZ + 999999) / 1000000);
    outb(0x43,0); // Latch both bytes of channel 0 without stopping the counter.
    uint16_t remaining = inb(0x40);
    remaining |= (uint16_t)inb(0x40) << 8;
    if(remaining > count && remaining <= (uint32_t)PIT_INPUT_HZ * (uint64_t)HEARTBEAT_US / 1000000) {
      pit_program(0x30,count ? count : 1);
      one_shot = true;
    }
    return;
  }
  uint32_t count = (uint32_t)((delay_us * lapic_hz + 999999) / 1000000);
  if(!count) { count = 1; }
  uint32_t remaining = read_lapic(LAPIC_TIMER_CURR);
  if(remaining <= count) { return; }
  write_lapic(LAPIC_TIMER_LVT,TIMER_VECTOR);
  write_lapic(LAPIC_TIMER_INIT,count);
  one_shot = true;
}

void lapic_timer_rearm(void) {
  if(hpet_events && !hpet_arm_event(HEARTBEAT_US,false)) {
    hpet_events = false;
    start_pit_events();
  }
  if(pit_clock) { (void)pit_elapsed_ns(); }
  if(pit_events) {
    if(lapic_clock) { (void)lapic_elapsed_ns(); }
    if(one_shot) {
      pit_program(0x34,(uint16_t)(PIT_INPUT_HZ * (uint64_t)HEARTBEAT_US / 1000000));
      one_shot = false;
    }
  } else if(one_shot) {
    // An overdue deadline can leave a one-tick initial count. Disarm it
    // before selecting periodic mode, which would repeat that interval.
    write_lapic(LAPIC_TIMER_INIT,0);
    write_lapic(LAPIC_TIMER_LVT,TIMER_VECTOR | (1u<<17));
    write_lapic(LAPIC_TIMER_INIT,heartbeat_count);
    one_shot = false;
  }
}

void timer_log_event_source(void) {
  const char* device = hpet_events ? "HPET" : pit_events ? "PIT" : "LAPIC";
  bool calibrated = hpet_events || pit_events || lapic_hz;
  serial_printf("timer: interrupts=%s heartbeat_us=%u one_shot=%s\n",
                device,calibrated ? HEARTBEAT_US : 0,calibrated ? "yes" : "no");
}

void timer_eoi(void) { write_lapic(LAPIC_EOI,0); }


void lapic_start_ap_ticks(void) {
  write_lapic(LAPIC_TIMER_DIV, DIV_BY_8);
  write_lapic(LAPIC_TIMER_LVT, SMP_TIMER_VECTOR | (1u << 17));
  write_lapic(LAPIC_TIMER_INIT, heartbeat_count);
}
