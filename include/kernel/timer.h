#ifndef MENIOS_INCLUDE_KERNEL_TIMER_H
#define MENIOS_INCLUDE_KERNEL_TIMER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <types.h>

#ifdef MENIOS_TIMER_SELFTEST
extern uint64_t timer_irq_entry_us;
struct timer_wait_trace {
  struct proc_info_t* task;
  uint64_t irq, ready, selected, switched;
  unsigned other_dispatches;
};
extern struct timer_wait_trace timer_wait_trace;
#endif
void timer_initialize(void);
void timer_selftest_start(void);
void timer_eoi();

uint64_t boot_time();

int show_clock(void*);

void register_timer_callback(void (*cb)(void*));

#ifdef __cplusplus
}
#endif

#endif // MENIOS_INCLUDE_KERNEL_TIMER_H
