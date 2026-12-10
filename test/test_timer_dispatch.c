#include "unity.h"

#include <kernel/hpet.h>
#include <kernel/timer.h>

static unsigned eoi_count;
static unsigned callback_count;
static void* callback_arg;

void timer_eoi(void) {
  eoi_count++;
}

uint64_t lapic_timer_initialize(bool* hpet) { (void)hpet; return 1000000000; }
void lapic_timer_rearm(void) {}
void timer_check_clocksource(void) {}
void timer_log_event_source(void) {}
void tsc_select_reference(uint64_t measured, bool hpet) { (void)measured; (void)hpet; }

int hpet_timer_initialize(void) {
  return HPET_OK;
}

void errk(const char* format, ...) {
  (void)format;
}

#define boot_time timer_test_boot_time
#include "../src/kernel/timer/timer.c"
#undef boot_time

static void scheduling_callback(void* arg) {
  // A scheduler callback can switch stacks and never return on this tick.
  TEST_ASSERT_EQUAL_UINT(1, eoi_count);
  callback_count++;
  callback_arg = arg;
}

void setUp(void) {
  eoi_count = callback_count = 0;
  callback_arg = NULL;
  last_callback = 0;
}

void tearDown(void) {}

void test_timer_acknowledges_before_scheduling_callback(void) {
  int frame;
  register_timer_callback(scheduling_callback);
  timer_handler(&frame);
  TEST_ASSERT_EQUAL_UINT(1, eoi_count);
  TEST_ASSERT_EQUAL_UINT(1, callback_count);
  TEST_ASSERT_EQUAL_PTR(&frame, callback_arg);
}

void test_timer_acknowledges_without_callbacks(void) {
  timer_handler(NULL);
  TEST_ASSERT_EQUAL_UINT(1, eoi_count);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_timer_acknowledges_before_scheduling_callback);
  RUN_TEST(test_timer_acknowledges_without_callbacks);
  return UNITY_END();
}
