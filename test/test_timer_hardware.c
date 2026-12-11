#include <kernel/arch/x86_64/apic.h>
#include <kernel/kernel.h>
#include <unity.h>

static uint64_t model_ns;
static uint32_t regs[256], count_at_periodic_enable;
static unsigned gate, poll_count;
static bool routed, hpet_stopped, high_byte;
static uint16_t pit_count, latched;

void write_lapic(uint32_t reg, uint32_t value) {
  if(reg == LAPIC_TIMER_LVT && (value & (1u << 17))) {
    count_at_periodic_enable = regs[LAPIC_TIMER_INIT/4];
  }
  regs[reg/4] = value;
  if(reg == LAPIC_TIMER_INIT) { regs[LAPIC_TIMER_CURR/4] = value; }
}
uint32_t read_lapic(uint32_t reg) { return regs[reg/4]; }
static void advance(unsigned ns) {
  model_ns += ns;
  regs[LAPIC_TIMER_CURR/4] -= ns / 8; // A 125 MHz divided LAPIC.
}
bool hpet_start_events(uint8_t vector, uint64_t us) { (void)vector; (void)us; return false; }
bool hpet_arm_event(uint64_t us, bool earlier_only) { (void)us; (void)earlier_only; return true; }
uint64_t hpet_elapsed_ns(void) { if(!hpet_stopped) { advance(1000); } return model_ns; }
uint64_t read_tsc(void) { return model_ns * 2; }
bool has_invariant_tsc(void) { return false; }
uint64_t tsc_ns_to_ticks(uint64_t ns) { return ns*2; }
uint64_t tsc_frequency_hz(void) { return 0; }
uint64_t tsc_ticks_to_ns(uint64_t ticks) { return ticks / 2; }
uint64_t interrupts_save_disable(void) { return 0; }
void interrupts_restore(uint64_t flags) { (void)flags; }
bool apic_route_isa_timer(uint8_t vector) { routed = vector == 0x20; return routed; }
void outb(uint16_t port, uint8_t value) {
  if(port == 0x61) { gate = value; if(value & 1) { poll_count = 0; } }
  if(port == 0x43 && value == 0x80) { latched = --pit_count; high_byte = false; }
}
uint8_t inb(uint16_t port) {
  if(port == 0x42) {
    uint8_t value = high_byte ? (uint8_t)(latched >> 8) : (uint8_t)latched;
    high_byte = !high_byte;
    return value;
  }
  if(port != 0x61 || !(gate & 1)) { return 0; }
  advance(1000);
  return ++poll_count >= 10000 ? 0x21 : 1;
}

#include "../src/kernel/timer/lapic.c"

void setUp(void) {
  model_ns = gate = poll_count = 0;
  routed = pit_events = one_shot = false;
  lapic_clock = pit_clock = hpet_stopped = false;
  pit_ticks = pit_count = 0;
  lapic_hz = 0;
}
void tearDown(void) {}

static void test_calibration_and_earliest_deadline(void) {
  bool hpet = true;
  uint64_t frequency = lapic_timer_initialize(&hpet);
  TEST_ASSERT_UINT64_WITHIN(1000000,2000000000,frequency);
  TEST_ASSERT_UINT64_WITHIN(200,125000,lapic_hz/1000);
  TEST_ASSERT_EQUAL_UINT32(TIMER_VECTOR | (1u << 17),regs[LAPIC_TIMER_LVT/4]);
  lapic_timer_deadline_us(500);
  uint32_t short_count = regs[LAPIC_TIMER_INIT/4];
  TEST_ASSERT_UINT_WITHIN(200,62500,short_count);
  lapic_timer_deadline_us(2000);
  TEST_ASSERT_EQUAL_UINT32(short_count,regs[LAPIC_TIMER_INIT/4]);
  lapic_timer_deadline_us(0);
  TEST_ASSERT_EQUAL_UINT32(1,regs[LAPIC_TIMER_INIT/4]);
  TEST_ASSERT_TRUE(one_shot);
  lapic_timer_rearm();
  TEST_ASSERT_EQUAL_UINT32(0,count_at_periodic_enable);
  TEST_ASSERT_FALSE(one_shot);
  TEST_ASSERT_EQUAL_UINT32(heartbeat_count,regs[LAPIC_TIMER_INIT/4]);
}

static void test_pit_reference_and_lapic_clock(void) {
  bool hpet = false;
  uint64_t hz = lapic_timer_initialize(&hpet);
  TEST_ASSERT_UINT64_WITHIN(1000000,2000000000,hz);
  TEST_ASSERT_EQUAL_UINT(0,gate);
  TEST_ASSERT_TRUE(lapic_use_as_clock());
  TEST_ASSERT_TRUE(routed);
  uint64_t start = lapic_elapsed_ns();
  advance(2000000);
  TEST_ASSERT_UINT64_WITHIN(1000,2000000,lapic_elapsed_ns()-start);
  last_count = 5;
  regs[LAPIC_TIMER_CURR/4] = UINT32_MAX - 5;
  uint64_t before = extended_ticks;
  lapic_timer_rearm();
  TEST_ASSERT_EQUAL_UINT64(10,extended_ticks - before);
}

static void test_stopped_hpet_retries_with_independent_pit_sample(void) {
  hpet_stopped = true;
  bool hpet = true;
  TEST_ASSERT_UINT64_WITHIN(1000000,2000000000,lapic_timer_initialize(&hpet));
  TEST_ASSERT_FALSE(hpet);
  TEST_ASSERT_EQUAL_UINT(0,gate);
}
static void test_pit_counter_extends_sixteen_bit_wrap(void) {
  TEST_ASSERT_TRUE(pit_use_as_clock());
  uint64_t start = pit_elapsed_ns();
  pit_count = (uint16_t)(pit_count - 40000);
  uint64_t middle = pit_elapsed_ns();
  pit_count = (uint16_t)(pit_count - 40000);
  uint64_t end = pit_elapsed_ns();
  TEST_ASSERT_TRUE(middle > start);
  TEST_ASSERT_UINT64_WITHIN(2000,67050000,end-start);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_stopped_hpet_retries_with_independent_pit_sample);
  RUN_TEST(test_pit_counter_extends_sixteen_bit_wrap);
  RUN_TEST(test_calibration_and_earliest_deadline);
  RUN_TEST(test_pit_reference_and_lapic_clock);
  return UNITY_END();
}
