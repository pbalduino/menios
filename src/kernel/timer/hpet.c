#include <kernel/hpet.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/pmm.h>
#include <uacpi/acpi.h>
#include <uacpi/tables.h>

static volatile uint64_t* registers;
static uint64_t origin;
static uint32_t period_fs;

hpet_status_t hpet_timer_initialize(void) {
  uacpi_table table;
  if(uacpi_table_find_by_signature("HPET",&table) != UACPI_STATUS_OK) { return HPET_ERROR; }
  struct acpi_hpet* hpet = table.ptr;
  uint64_t base = 0;
  if(hpet->hdr.length >= sizeof(*hpet) && hpet->address.address_space_id == ACPI_SYSTEM_MEMORY &&
     !hpet->address.register_bit_offset) { base = hpet->address.address; }
  uacpi_table_unref(&table);
  if(!base || (base & 7) || base > UINT64_MAX - 0x500) { return HPET_ERROR; }
  uintptr_t virt = physical_to_virtual(base);
  if(virtual_to_physical(virt) != base || virtual_to_physical(virt + 0x4ff) != base + 0x4ff) { return HPET_ERROR; }
  volatile uint64_t* mmio = (void*)virt;
  uint64_t cap = mmio[HPET_REG_CAPABILITIES/8];
  uint32_t period = cap >> 32;
  if(!(cap & (1u<<13)) || !period || period > 100000000) { return HPET_ERROR; }
  mmio[HPET_REG_CONFIGURATION/8] |= 1;
  uint64_t start = mmio[HPET_REG_MAIN_COUNTER/8];
  for(unsigned i = 0; i < 100000; ++i) {
    if(mmio[HPET_REG_MAIN_COUNTER/8] != start) {
      period_fs = period;
      origin = start;
      registers = mmio;
      return HPET_OK;
    }
  }
  return HPET_ERROR;
}

uint64_t hpet_resolution_ns(void) { return (period_fs + 999999u) / 1000000u; }

uint64_t hpet_elapsed_ns(void) {
  uint64_t ticks = registers[HPET_REG_MAIN_COUNTER/8] - origin;
  // Split before multiplying to preserve long uptimes without a 128-bit divide.
  return ticks / 1000000 * period_fs + ticks % 1000000 * period_fs / 1000000;
}

static uint64_t event_deadline;

bool hpet_arm_event(uint64_t delay_us, bool earlier_only) {
  uint64_t now = registers[HPET_REG_MAIN_COUNTER/8];
  uint64_t ticks = (delay_us * 1000000000 + period_fs - 1) / period_fs;
  if(!ticks) { ticks = 1; }
  // A comparator which has already fired has an interrupt pending.
  if(earlier_only && (event_deadline <= now || event_deadline - now <= ticks)) { return true; }
  // Retry a missed equality match with sufficient lead for the MMIO write.
  for(unsigned attempt = 0; attempt < 4; ++attempt) {
    event_deadline = now + ticks;
    registers[HPET_REG_TIMER0_COMPARATOR/8] = event_deadline;
    uint64_t after = registers[HPET_REG_MAIN_COUNTER/8];
    if(after < event_deadline) { return true; }
    ticks = 2 * (after - now + 1);
    now = after;
  }
  registers[HPET_REG_TIMER0_CONFIG/8] &= ~(1u<<2);
  registers[HPET_REG_CONFIGURATION/8] &= ~2u;
  return false;
}

bool hpet_start_events(uint8_t vector, uint64_t interval_us) {
  if(!registers || (registers[HPET_REG_CONFIGURATION/8] & 2)) { return false; }
  uint64_t cap = registers[HPET_REG_CAPABILITIES/8];
  if(!(cap & ACPI_HPET_LEGACY_REPLACEMENT_IRQ_ROUTING_CAPABLE)) { return false; }
  // Legacy replacement routes comparator 0 to the platform's ISA timer IRQ.
  // Leave firmware-owned comparators and their interrupt routes alone.
  unsigned count = 1 + ((cap >> 8) & 31);
  for(unsigned i = 0; i < count; ++i) {
    unsigned config = (HPET_REG_TIMER0_CONFIG + 0x20*i)/8;
    if(registers[config] & (1u<<2)) { return false; }
  }
  if(!apic_route_isa_timer(vector)) { return false; }
  uint64_t config = registers[HPET_REG_TIMER0_CONFIG/8];
  config &= ~((1u<<1) | (1u<<3) | (1u<<6) | (1u<<8) | (1u<<14));
  registers[HPET_REG_CONFIGURATION/8] |= 3;
  registers[HPET_REG_TIMER0_CONFIG/8] = config | (1u<<2);
  return hpet_arm_event(interval_us,false);
}
