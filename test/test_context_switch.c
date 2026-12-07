#include "unity.h"

#include <stdint.h>
#include <string.h>

// Exercise the real stack switch; the other host tests stub the scheduler.
__asm__(".include \"src/kernel/arch/x86_64/context_switch.S\"\n.text\n");
extern void context_switch(uint64_t* previous_rsp, uint64_t next_rsp);

static _Alignas(16) unsigned char task_stack[65536];
static uint64_t main_rsp;
static uint64_t task_rsp;
static unsigned task_visits;
static unsigned register_errors;

static void task_entry(void) {
  register uint64_t value asm("r12") = 0xabcdef0123456789ull;
  for(;;) {
    asm volatile("" : "+r"(value));
    task_visits++;
    context_switch(&task_rsp, main_rsp);
    asm volatile("" : "+r"(value));
    if(value != 0xabcdef0123456789ull) {
      register_errors++;
    }
  }
}

void setUp(void) {
  memset(task_stack, 0, sizeof(task_stack));
  // Six saved registers, return address, then padding for the SysV C entry.
  uint64_t* frame = (uint64_t*)(task_stack + sizeof(task_stack)) - 8;
  frame[6] = (uint64_t)task_entry;
  task_rsp = (uint64_t)frame;
  main_rsp = 0;
  task_visits = register_errors = 0;
}

void tearDown(void) {}

void test_context_switch_preserves_c_call_state_across_stacks(void) {
  register uint64_t value asm("r12") = 0x123456789abcdef0ull;
  for(unsigned visit = 1; visit <= 8; visit++) {
    asm volatile("" : "+r"(value));
    context_switch(&main_rsp, task_rsp);
    asm volatile("" : "+r"(value));
    TEST_ASSERT_EQUAL_HEX64(0x123456789abcdef0ull, value);
    TEST_ASSERT_EQUAL_UINT(visit, task_visits);
    TEST_ASSERT_EQUAL_UINT(0, register_errors);
  }
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_context_switch_preserves_c_call_state_across_stacks);
  return UNITY_END();
}
