#include <boot/limine.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/arch/x86_64/cpu.h>
#include <kernel/arch/x86_64/gdt.h>
#include <kernel/arch/x86_64/idt.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/smp.h>
#include <kernel/tsc.h>

static volatile struct limine_smp_request boot_mp = { .id = LIMINE_SMP_REQUEST };
static struct percpu* ap_stacks;
#define AP_STACK_SIZE 16384

extern void smp_enter_stack(uintptr_t top, struct smp_cpu* cpu) __attribute__((noreturn));

void smp_ap_idle(struct smp_cpu* cpu) {
  uintptr_t rsp;
  asm volatile("mov %%rsp, %0" : "=r"(rsp));
  cpu->initial_rsp = rsp;
  gdt_initialize_ap(cpu->local_gdt, cpu->stack_top);
  idt_load_current();
  cpu_enable_sse();
  enum cpu_state expected = CPU_STARTING;
  if(apic_current_processor_id() == cpu->apic_id && rsp < cpu->stack_top &&
     rsp >= cpu->stack_top - AP_STACK_SIZE) {
    __atomic_compare_exchange_n(&cpu->state, &expected, CPU_ONLINE, false,
                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
  }
  for(;;) { asm volatile("cli; hlt"); }
}

static void smp_ap_entry(struct limine_smp_info* info) {
  asm volatile("cli");
  // Limine owns the transition to long mode. Select the same kernel mappings
  // as the BSP before dereferencing dynamically allocated CPU-local storage.
  uintptr_t root = pmm_get_kernel_cr3();
  asm volatile("mov %0, %%cr3" : : "r"(root) : "memory");
  struct smp_cpu* cpu = (void*)(uintptr_t)info->extra_argument;
  smp_enter_stack(cpu->stack_top, cpu);
}

void smp_start_aps(void) {
  struct limine_smp_response* boot = boot_mp.response;
  if(!boot || smp_cpu_count() <= 1) { return; }
  ap_stacks = percpu_alloc(AP_STACK_SIZE, 64);
  struct percpu* gdts = percpu_alloc(gdt_ap_storage_size(), 64);
  if(!ap_stacks || !gdts) {
    percpu_free(ap_stacks);
    percpu_free(gdts);
    serial_log("SMP AP startup: insufficient memory");
    return;
  }
  for(size_t i = 0; i < boot->cpu_count; ++i) {
    struct limine_smp_info* info = boot->cpus[i];
    struct smp_cpu* cpu = smp_find_cpu(info->lapic_id);
    if(!cpu || cpu == smp_cpu_at(0) || cpu->state != CPU_OFFLINE) { continue; }
    size_t index = cpu - smp_cpu_at(0);
    cpu->local_gdt = percpu_at(gdts, index);
    cpu->stack_top = (uintptr_t)percpu_at(ap_stacks, index) + AP_STACK_SIZE;
    cpu->state = CPU_STARTING;
    info->extra_argument = (uintptr_t)cpu;
    __atomic_store_n(&info->goto_address, smp_ap_entry, __ATOMIC_RELEASE);
    uint64_t start = read_tsc();
    while(__atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) == CPU_STARTING &&
          read_tsc() - start < tsc_frequency_hz()) { asm volatile("pause"); }
    enum cpu_state expected = CPU_STARTING;
    __atomic_compare_exchange_n(&cpu->state, &expected, CPU_FAILED, false,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    if(__atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) == CPU_ONLINE) {
      serial_printf("SMP online cpu=%zu apic=%u rsp=%lx top=%lx\n", index,
                    cpu->apic_id, cpu->initial_rsp, cpu->stack_top);
    } else { serial_printf("SMP startup failed cpu=%zu apic=%u\n", index, cpu->apic_id); }
  }
}
