#include "unity.h"
#include <stdint.h>
#include <kernel/smp_scheduler.h>

extern uint64_t exercise_keyboard_entry(void);
extern uint64_t handler_alignment;
extern uint64_t handler_flags;

// Unused entry points referenced by the production IDT assembly.
void idt_generic_isr_handler(void) {}
void idt_df_isr_handler(void) {}
void idt_gpf_isr_handler(void) {}
void idt_pf_isr_handler(void) {}
void timer_handler(void) {}
void smp_user_offer(cpu_state_p frame) { (void)frame; }
void smp_user_kernel_entry(bool swapped_gs) { (void)swapped_gs; }
void ahci_irq_handler(void) {}
void syscall_dispatch(void) {}
void serial_printf(void) {}
void irq_dispatch(void) {}
void syscall_trace_return(void) {}
uint64_t syscall_last_return_value;
uint64_t syscall_last_return_slot_value;

void setUp(void) {}
void tearDown(void) {}

void test_keyboard_interrupt_preserves_live_registers(void) {
  TEST_ASSERT_EQUAL_HEX64(0, exercise_keyboard_entry());
  TEST_ASSERT_EQUAL_UINT64(8, handler_alignment);
  TEST_ASSERT_EQUAL_HEX64(0, handler_flags & ((1u << 10) | (1u << 18)));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_keyboard_interrupt_preserves_live_registers);
  return UNITY_END();
}
