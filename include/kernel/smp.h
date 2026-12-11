#ifndef MENIOS_KERNEL_SMP_H
#define MENIOS_KERNEL_SMP_H

#include <kernel/spinlock.h>
#include <stddef.h>
#include <stdint.h>

enum cpu_state { CPU_OFFLINE, CPU_STARTING, CPU_ONLINE, CPU_FAILED };

struct smp_cpu {
  uint32_t apic_id;
  uint32_t acpi_uid;
  uint32_t flags;
  enum cpu_state state;
  uintptr_t stack_top;
  uintptr_t initial_rsp;
  void* local_gdt;
  uint64_t ipi_count;
  spinlock_t call_lock;
  struct smp_call* call_head;
  struct smp_call* call_tail;
  uint64_t calls_completed;
  uint64_t dispatches;
  uint64_t steals;
};

void smp_start_aps(void);
void smp_flush_kernel_tlb(void);
bool smp_kick_cpu(size_t index);
size_t smp_cpu_count(void);
struct smp_cpu* smp_cpu_at(size_t index);
struct smp_cpu* smp_find_cpu(uint32_t apic_id);

#endif
