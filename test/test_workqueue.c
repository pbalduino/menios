#define MENIOS_KERNEL 1
#include <unity.h>
#include <string.h>
#include <stdlib.h>
#include "host_sync.h"
#include "../src/kernel/core/workqueue.c"
#include "../src/kernel/acpi/uacpi_menios.c"

proc_info_p current;
static proc_info_t worker;
static _Thread_local bool irq_enabled = true;
static _Thread_local bool in_irq;
static void* wait_mutex;
static void* wait_cond;
static void* control;
static void* changed;
static unsigned calls, waits, wakes;
static bool callback_entered, callback_release, idle_returned;
static bool submit_during_start, fail_start;
static void (*restore_hook)(void);

uint64_t interrupts_save_disable(void) {
  uint64_t flags = irq_enabled ? 512 : 0;
  irq_enabled = false;
  return flags;
}
void interrupts_restore(uint64_t flags) {
  TEST_ASSERT_FALSE(irq_enabled);
  TEST_ASSERT_FALSE(spinlock_is_locked(&workqueue_state.lock));
  irq_enabled = (flags & 512) != 0;
  if(irq_enabled && restore_hook) {
    void (*hook)(void) = restore_hook;
    restore_hook = NULL;
    hook();
  }
}
void proc_mark_ready(proc_info_p proc) {
  TEST_ASSERT_FALSE(irq_enabled);
  proc->state = PROC_STATE_READY;
  wakes++;
}
void proc_request_yield(void) { TEST_ASSERT_FALSE(irq_enabled); }
void* kmalloc(size_t size) {
  (void)size;
  TEST_FAIL_MESSAGE("IRQ work submission must not allocate");
  return NULL;
}
void kfree(void* ptr) {
  (void)ptr;
  TEST_FAIL_MESSAGE("work completion must return its preallocated slot");
}
int kmutex_lock(kmutex_t* mutex) {
  (void)mutex;
  TEST_ASSERT_FALSE(in_irq);
  host_lock(wait_mutex);
  return 0;
}
int kmutex_unlock(kmutex_t* mutex) {
  (void)mutex;
  TEST_ASSERT_FALSE(in_irq);
  host_unlock(wait_mutex);
  return 0;
}
void kcondvar_broadcast(kcondvar_t* cv) {
  (void)cv;
  TEST_ASSERT_FALSE(in_irq);
  host_broadcast(wait_cond);
}
void kcondvar_wait(kcondvar_t* cv, kmutex_t* mutex) {
  (void)cv;
  (void)mutex;
  host_lock(control);
  waits++;
  host_broadcast(changed);
  host_unlock(control);
  host_wait(wait_cond, wait_mutex);
}
static void count_callback(void* arg) {
  TEST_ASSERT_FALSE(in_irq);
  TEST_ASSERT_FALSE(spinlock_is_locked(&workqueue_state.lock));
  TEST_ASSERT_EQUAL_UINT(1, workqueue_state.active_count);
  TEST_ASSERT_EQUAL_UINT(calls, (uintptr_t)arg);
  calls++;
}
int kthread_create(kthread_t* thread, const char* name, int (*entry)(void*), void* arg) {
  (void)name;
  (void)entry;
  (void)arg;
  if(submit_during_start) {
    TEST_ASSERT_EQUAL_INT(0, workqueue_submit(WORKQUEUE_CLASS_GENERIC, count_callback, (void*)1));
  }
  if(fail_start) { return -ENOMEM; }
  thread->proc = &worker;
  return 0;
}
void workqueue_test_wait_cycle(void) {
  TEST_ASSERT_FALSE(irq_enabled);
  in_irq = true;
  TEST_ASSERT_EQUAL_INT(0, workqueue_submit(WORKQUEUE_CLASS_ACPI_GPE, count_callback, NULL));
  TEST_ASSERT_FALSE(irq_enabled);
  in_irq = false;
}
void setUp(void) {
  memset(&workqueue_state, 0, sizeof(workqueue_state));
  memset(&worker, 0, sizeof(worker));
  current = &worker;
  worker.state = PROC_STATE_RUNNING;
  irq_enabled = true;
  in_irq = false;
  calls = waits = wakes = 0;
  submit_during_start = fail_start = false;
  callback_entered = callback_release = idle_returned = false;
  restore_hook = NULL;
  wait_mutex = host_mutex_create();
  wait_cond = host_cond_create();
  control = host_mutex_create();
  changed = host_cond_create();
  workqueue_initialize();
}
void tearDown(void) {
  TEST_ASSERT_EQUAL_UINT(0, workqueue_state.pending_count);
  TEST_ASSERT_EQUAL_UINT(0, workqueue_state.active_count);
  host_cond_destroy(changed);
  host_mutex_destroy(control);
  host_cond_destroy(wait_cond);
  host_mutex_destroy(wait_mutex);
}
static void test_irq_submission_is_bounded_and_all_accepted_jobs_run_once(void) {
  irq_enabled = false;
  in_irq = true;
  for(unsigned i = 0; i < WORKQUEUE_CAPACITY; i++) {
    TEST_ASSERT_EQUAL_INT(UACPI_STATUS_OK,
      uacpi_kernel_schedule_work(UACPI_WORK_GPE_EXECUTION, count_callback, (void*)(uintptr_t)i));
  }
  TEST_ASSERT_EQUAL_INT(UACPI_STATUS_OUT_OF_MEMORY,
    uacpi_kernel_schedule_work(UACPI_WORK_NOTIFICATION, count_callback, NULL));
  TEST_ASSERT_EQUAL_UINT(0, calls);
  TEST_ASSERT_FALSE(irq_enabled);
  in_irq = false;
  irq_enabled = true;
  workqueue_wait_idle();
  TEST_ASSERT_EQUAL_UINT(WORKQUEUE_CAPACITY, calls);
  TEST_ASSERT_EQUAL_INT(0, workqueue_submit(WORKQUEUE_CLASS_GENERIC, count_callback, (void*)(uintptr_t)calls));
  workqueue_wait_idle();
  TEST_ASSERT_EQUAL_UINT(WORKQUEUE_CAPACITY + 1, calls);
}
static void test_submission_during_startup_is_not_lost_or_duplicated(void) {
  workqueue_submit(WORKQUEUE_CLASS_GENERIC, count_callback, NULL);
  submit_during_start = true;
  workqueue_start();
  TEST_ASSERT_TRUE(workqueue_state.started);
  TEST_ASSERT_TRUE(workqueue_run_one(false));
  TEST_ASSERT_TRUE(workqueue_run_one(false));
  TEST_ASSERT_FALSE(workqueue_run_one(false));
  workqueue_wait_idle();
  TEST_ASSERT_EQUAL_UINT(2, calls);
}
static void test_failed_start_retains_boot_thread_fallback(void) {
  fail_start = true;
  workqueue_submit(WORKQUEUE_CLASS_GENERIC, count_callback, NULL);
  workqueue_start();
  TEST_ASSERT_FALSE(workqueue_state.started);
  workqueue_wait_idle();
  TEST_ASSERT_EQUAL_UINT(1, calls);
}
static void test_irq_at_worker_park_is_observed_before_sleep(void) {
  workqueue_start();
  TEST_ASSERT_TRUE(workqueue_run_one(true));
  TEST_ASSERT_EQUAL_UINT(1, calls);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_RUNNING, worker.state);
  TEST_ASSERT_NULL(workqueue_state.waiter);
  TEST_ASSERT_TRUE(irq_enabled);
}
static void pending_irq(void) {
  TEST_ASSERT_FALSE(spinlock_is_locked(&workqueue_state.lock));
  uint64_t flags = interrupts_save_disable();
  in_irq = true;
  workqueue_submit(WORKQUEUE_CLASS_GENERIC, count_callback, (void*)1);
  in_irq = false;
  interrupts_restore(flags);
}
static void test_pending_irq_runs_after_queue_lock_is_released(void) {
  restore_hook = pending_irq;
  workqueue_submit(WORKQUEUE_CLASS_GENERIC, count_callback, NULL);
  TEST_ASSERT_NULL(restore_hook);
  workqueue_wait_idle();
  TEST_ASSERT_EQUAL_UINT(2, calls);
}
static void blocking_callback(void* arg) {
  (void)arg;
  host_lock(control);
  callback_entered = true;
  host_broadcast(changed);
  while(!callback_release) { host_wait(changed, control); }
  host_unlock(control);
}
static void* run_callback(void* arg) {
  (void)arg;
  workqueue_run_one(false);
  return NULL;
}
static void* await_idle(void* arg) {
  (void)arg;
  workqueue_wait_idle();
  host_lock(control);
  idle_returned = true;
  host_broadcast(changed);
  host_unlock(control);
  return NULL;
}
static void test_idle_wait_includes_currently_executing_callback(void) {
  workqueue_start();
  workqueue_submit(WORKQUEUE_CLASS_GENERIC, blocking_callback, NULL);
  void* task = host_start(run_callback, NULL);
  host_lock(control);
  while(!callback_entered) { host_wait(changed, control); }
  host_unlock(control);
  void* idle = host_start(await_idle, NULL);
  host_lock(control);
  while(waits == 0 && !idle_returned) { host_wait(changed, control); }
  TEST_ASSERT_FALSE(idle_returned);
  callback_release = true;
  host_broadcast(changed);
  host_unlock(control);
  host_join(task);
  host_join(idle);
  TEST_ASSERT_TRUE(idle_returned);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_irq_submission_is_bounded_and_all_accepted_jobs_run_once);
  RUN_TEST(test_submission_during_startup_is_not_lost_or_duplicated);
  RUN_TEST(test_failed_start_retains_boot_thread_fallback);
  RUN_TEST(test_irq_at_worker_park_is_observed_before_sleep);
  RUN_TEST(test_pending_irq_runs_after_queue_lock_is_released);
  RUN_TEST(test_idle_wait_includes_currently_executing_callback);
  return UNITY_END();
}
