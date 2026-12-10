#include "unity.h"
#include "../src/kernel/timer/hpet.c"

static uint64_t mmio[160];
static bool routed;
bool apic_route_isa_timer(uint8_t vector) { routed = vector == 0x20; return routed; }

void setUp(void) {
  for(unsigned i=0; i<160; ++i) { mmio[i] = 0; }
  registers = mmio;
  period_fs = 10000000;
  origin = 0;
  routed = false;
  mmio[HPET_REG_CAPABILITIES/8] = ACPI_HPET_LEGACY_REPLACEMENT_IRQ_ROUTING_CAPABLE | (1<<8);
  mmio[HPET_REG_MAIN_COUNTER/8] = 17;
}
void tearDown(void) {}

static void test_one_shot_preserves_earliest_comparator(void) {
  TEST_ASSERT_TRUE(hpet_start_events(0x20,4000));
  TEST_ASSERT_TRUE(routed);
  TEST_ASSERT_EQUAL_UINT64(400017,mmio[HPET_REG_TIMER0_COMPARATOR/8]);
  TEST_ASSERT_TRUE(hpet_arm_event(200,true));
  TEST_ASSERT_TRUE(hpet_arm_event(400,true));
  TEST_ASSERT_EQUAL_UINT64(20017,mmio[HPET_REG_TIMER0_COMPARATOR/8]);
  mmio[HPET_REG_MAIN_COUNTER/8]=20017;
  TEST_ASSERT_TRUE(hpet_arm_event(400,true));
  TEST_ASSERT_EQUAL_UINT64(20017,mmio[HPET_REG_TIMER0_COMPARATOR/8]);
  TEST_ASSERT_TRUE(hpet_arm_event(4000,false));
  TEST_ASSERT_EQUAL_UINT64(420017,mmio[HPET_REG_TIMER0_COMPARATOR/8]);
}
static void test_active_comparator_preserves_firmware_route(void) {
  mmio[HPET_REG_TIMER1_CONFIG/8] = 4;
  TEST_ASSERT_FALSE(hpet_start_events(0x20,4000));
  TEST_ASSERT_FALSE(routed);
  TEST_ASSERT_EQUAL_UINT64(0,mmio[HPET_REG_CONFIGURATION/8]);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_one_shot_preserves_earliest_comparator);
  RUN_TEST(test_active_comparator_preserves_firmware_route);
  return UNITY_END();
}
