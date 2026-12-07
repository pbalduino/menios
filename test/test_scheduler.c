#include <unity.h>
#include <stdlib.h>
#include <string.h>

// Exercise the real scheduler, including its private queue operations.
#include "../src/kernel/proc/proc.c"

static bool irq_enabled;
static unsigned irq_saves;
static unsigned irq_restores;
static proc_info_p expected_ready;
static proc_info_t first;
static proc_info_t second;

uint64_t interrupts_save_disable(void) {
  uint64_t flags = irq_enabled ? (1ull << 9) : 0;
  irq_enabled = false;
  irq_saves++;
  return flags;
}

void interrupts_restore(uint64_t flags) {
  TEST_ASSERT_FALSE(irq_enabled);
  if(expected_ready) {
    TEST_ASSERT_EQUAL_INT(PROC_STATE_READY, expected_ready->state);
    TEST_ASSERT_EQUAL_PTR(expected_ready, ready_queues[PROC_PRIO_NORMAL].tail);
    TEST_ASSERT_NULL(expected_ready->next);
    TEST_ASSERT_EQUAL_UINT64(expected_ready->quantum_us, expected_ready->time_slice_remaining_us);
  }
  irq_restores++;
  irq_enabled = (flags & (1ull << 9)) != 0;
}

void setUp(void) {
  memset(ready_queues, 0, sizeof(ready_queues));
  sleep_queue_head = NULL;
  scheduler_actions = 0;
  memset(&first, 0, sizeof(first));
  memset(&second, 0, sizeof(second));
  first.priority = second.priority = PROC_PRIO_NORMAL;
  first.quantum_us = second.quantum_us = 8000;
  irq_enabled = true;
  irq_saves = irq_restores = 0;
  expected_ready = NULL;
}

void tearDown(void) {
  TEST_ASSERT_EQUAL_UINT(irq_saves, irq_restores);
}

static void enqueue_pair(bool enabled) {
  irq_enabled = enabled;
  expected_ready = &first;
  proc_execute(&first);
  expected_ready = &second;
  proc_execute(&second);
  TEST_ASSERT_EQUAL_UINT(2, irq_saves);
  TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].head);
  TEST_ASSERT_EQUAL_PTR(&second, first.next);
}

void test_execute_restores_enabled_interrupts(void) {
  enqueue_pair(true);
}

void test_execute_preserves_disabled_interrupts(void) {
  enqueue_pair(false);
}

void test_wakeup_removes_sleeping_task_and_does_not_enqueue_twice(void) {
  first.state = PROC_STATE_SLEEPING;
  first.sleep_until = 100;
  sleep_queue_head = &first;
  expected_ready = &first;
  irq_enabled = false;
  proc_mark_ready(&first);
  proc_mark_ready(&first);
  TEST_ASSERT_EQUAL_UINT(2, irq_saves);
  TEST_ASSERT_FALSE(irq_enabled);
  TEST_ASSERT_NULL(sleep_queue_head);
  TEST_ASSERT_EQUAL_UINT64(0, first.sleep_until);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].head);
  TEST_ASSERT_BITS_HIGH(SCHED_ACTION_FORCE, scheduler_actions);
}

void test_terminated_task_is_not_woken(void) {
  first.state = PROC_STATE_TERMINATED;
  proc_mark_ready(&first);
  TEST_ASSERT_TRUE(irq_enabled);
  TEST_ASSERT_NULL(ready_queues[PROC_PRIO_NORMAL].head);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_execute_restores_enabled_interrupts);
  RUN_TEST(test_execute_preserves_disabled_interrupts);
  RUN_TEST(test_wakeup_removes_sleeping_task_and_does_not_enqueue_twice);
  RUN_TEST(test_terminated_task_is_not_woken);
  return UNITY_END();
}
