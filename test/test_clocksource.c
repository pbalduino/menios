#include "unity.h"
#include "../src/kernel/timer/tsc.c"

static uint64_t hpet_now;
static bool lapic_started;

uint64_t boot_time(void) { return 0; }
uint64_t hpet_resolution_ns(void) { return 10; }
uint64_t lapic_clock_hz(void) { return 125000000; }
uint64_t hpet_elapsed_ns(void) { return hpet_now; }
uint64_t lapic_elapsed_ns(void) { return 100; }
uint64_t pit_elapsed_ns(void) { return 50; }
bool lapic_use_as_clock(void) { lapic_started = true; return true; }
bool pit_use_as_clock(void) { return true; }
int serial_printf(const char* message, ...) { (void)message; return 0; }

void setUp(void) {
  tsc_override_calibration(1000000000,0);
  source = CLOCKSOURCE_TSC;
  source_base = source_origin = clock_version = bad_samples = 0;
  previous_tsc = previous_hpet = hpet_now = 0;
  monitor_hpet = true;
  lapic_started = false;
}
void tearDown(void) {}

static void sample(uint64_t tsc_delta, uint64_t hpet_delta) {
  hpet_now += hpet_delta;
  compare_clocks(previous_tsc + tsc_delta,hpet_now);
}

static void test_watchdog_requires_consecutive_drift_and_preserves_time(void) {
  sample(1600,1000);
  sample(1000,1000);
  sample(1600,1000);
  sample(1600,1000);
  TEST_ASSERT_EQUAL_INT(CLOCKSOURCE_TSC,source);
  uint64_t before = ns_from_boot();
  sample(1600,1000);
  TEST_ASSERT_EQUAL_INT(CLOCKSOURCE_HPET,source);
  TEST_ASSERT_EQUAL_UINT64(10,clocksource_resolution_ns());
  uint64_t installed = ns_from_boot();
  TEST_ASSERT_TRUE(installed >= before);
  hpet_now += 310;
  TEST_ASSERT_EQUAL_UINT64(installed + 310,ns_from_boot());
}

static void test_stalled_hpet_switches_to_lapic_once(void) {
  install_source(CLOCKSOURCE_HPET,8000);
  sample(1000,0);
  sample(1000,0);
  sample(1000,0);
  TEST_ASSERT_EQUAL_INT(CLOCKSOURCE_LAPIC,source);
  TEST_ASSERT_TRUE(lapic_started);
  TEST_ASSERT_EQUAL_UINT64(8,clocksource_resolution_ns());
  TEST_ASSERT_FALSE(monitor_hpet);
  TEST_ASSERT_EQUAL_UINT64(8000,ns_from_boot());
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_watchdog_requires_consecutive_drift_and_preserves_time);
  RUN_TEST(test_stalled_hpet_switches_to_lapic_once);
  return UNITY_END();
}
