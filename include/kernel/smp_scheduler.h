#ifndef MENIOS_SMP_SCHEDULER_H
#define MENIOS_SMP_SCHEDULER_H
#include <kernel/thread.h>

#define SMP_TIMER_VECTOR 0xf2
void smp_timer_entry(void);
void smp_timer_tick(void);
void smp_thread_selftest_start(void);
void lapic_start_ap_ticks(void);
bool smp_schedule_one(void);
bool smp_thread_active(void);
void smp_thread_sleep(uint64_t ms);
void smp_thread_exit(int code) __attribute__((noreturn));
int smp_thread_join(kthread_t* thread);
#endif
