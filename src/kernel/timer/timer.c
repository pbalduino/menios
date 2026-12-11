#include <boot/limine.h>

#include <kernel/arch/x86_64/apic.h>
#include <kernel/console.h>
#include <kernel/kernel.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/poll.h>
#include <kernel/rtc.h>
#include <kernel/hpet.h>
#include <kernel/serial.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/tsc.h>

#include <stdio.h>
#include <types.h>

extern void reset_timer();

static volatile struct limine_boot_time_request boot_time_request = {
  .id = LIMINE_BOOT_TIME_REQUEST,
  .revision = 3
};

static uint64_t tick = 0;

void (*callback[16])(void*);
int last_callback = 0;

#ifdef MENIOS_TIMER_SELFTEST
uint64_t timer_irq_entry_us;
#endif

void timer_handler(void* arg) {
#ifdef MENIOS_TIMER_SELFTEST
  timer_irq_entry_us = timer_wait_trace.task ? unix_time_us() : 0;
#endif
  tick++;
  // Scheduling callbacks can switch stacks before returning. Acknowledge now
  // so the next process can receive timer interrupts and be preempted.
  lapic_timer_rearm();
  timer_eoi();
  timer_check_clocksource();
  poll_tick();
  for(int i = 0; i < last_callback; i++) {
    if(callback[i] != NULL) {
      callback[i](arg);
    }
  }
}

void register_timer_callback(void (*cb)(void*)) {
  callback[last_callback++] = cb;
}

void timer_initialize(void) {
  logk("Initing timer\n");
  for(int i = 0; i < 16; i++) {
    callback[i] = NULL;
  };

  tsc_initialize();
  bool hpet_ready = hpet_timer_initialize() == HPET_OK;
  uint64_t measured_hz = lapic_timer_initialize(&hpet_ready);
  tsc_select_reference(measured_hz, hpet_ready);
  timer_log_event_source();
}

uint64_t boot_time() {
  if(boot_time_request.response == NULL || boot_time_request.response->boot_time == 0) {
    printf("Boot time not available, halting\n");
    halt();
    return 0;
  } else {
    return boot_time_request.response->boot_time;
  }
}
