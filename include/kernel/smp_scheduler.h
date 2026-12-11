#ifndef MENIOS_SMP_SCHEDULER_H
#define MENIOS_SMP_SCHEDULER_H
#include <kernel/thread.h>
#include <kernel/proc.h>

#define SMP_TIMER_VECTOR 0xf2
void smp_timer_entry(void);
void smp_timer_tick(cpu_state_p frame);
void smp_user_offer(cpu_state_p frame);
void smp_user_kernel_entry(bool swapped_gs);
void smp_publish_stacks(void);
void smp_collect_mutex_requests(void);
bool smp_enter_mutex_service(void);
void smp_leave_mutex_service(void);
void smp_requeue_priority(proc_info_p task, uint8_t priority);
extern proc_info_p smp_mutex_tasks;
void smp_user_collect(void);
void smp_user_quiesce(proc_info_p group);
bool smp_has_remote_users(void);
void smp_thread_selftest_start(void);
void lapic_start_ap_ticks(void);
bool smp_schedule_one(void);
bool smp_thread_active(void);
void smp_thread_sleep(uint64_t ms);
void smp_thread_exit(int code) __attribute__((noreturn));
int smp_thread_join(kthread_t* thread);
#endif
