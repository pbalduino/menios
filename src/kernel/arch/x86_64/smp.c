#include <kernel/smp_scheduler.h>
#include <kernel/proc.h>
#include <boot/limine.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/arch/x86_64/cpu.h>
#include <kernel/arch/x86_64/gdt.h>
#include <kernel/arch/x86_64/idt.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/kernel.h>
#include <kernel/msr.h>
#include <kernel/serial.h>
#include <kernel/smp.h>
#include <kernel/smp_call.h>
#include <kernel/syscall_entry.h>
#include <errno.h>
#include <assert.h>
#include <kernel/tsc.h>

static volatile struct limine_smp_request boot_mp = { .id = LIMINE_SMP_REQUEST };
static struct percpu* ap_stacks;
#define AP_STACK_SIZE 16384

extern void smp_enter_stack(uintptr_t top, struct smp_cpu* cpu) __attribute__((noreturn));

enum { IPI_VECTOR = 0xf1, TLB_VECTOR = 0xf3, SPURIOUS_VECTOR = 0xff, LAPIC_ICR = 0x300, LAPIC_ICR_HIGH = 0x310 };
extern void smp_ipi_entry(void);
extern void smp_spurious_entry(void);
extern void smp_tlb_entry(void);

static bool send_ipi(uint32_t apic_id, unsigned vector) {
  if(apic_is_x2apic_enabled()) {
    msr_write(IA32_X2APIC_BASE + (LAPIC_ICR >> 4), ((uint64_t)apic_id << 32) | vector);
    return true;
  }
  if(apic_id > 255) { return false; }
  uint64_t flags = interrupts_save_disable();
  unsigned attempts = 100000;
  while((read_lapic(LAPIC_ICR) & (1u << 12)) && --attempts) { asm volatile("pause"); }
  if(attempts) {
    write_lapic(LAPIC_ICR_HIGH, apic_id << 24);
    write_lapic(LAPIC_ICR, vector);
  }
  interrupts_restore(flags);
  return attempts != 0;
}

static uint64_t tlb_epoch;
static bool tlb_live;
static DEFINE_PERCPU(uint64_t, tlb_ack);

// IRQ-masked lock holders can service a shootdown without taking another lock.
void smp_service_tlb(void) {
  if(!__atomic_load_n(&tlb_live, __ATOMIC_ACQUIRE)) { return; }
  uint64_t flags = interrupts_save_disable();
  uint64_t epoch = __atomic_load_n(&tlb_epoch, __ATOMIC_ACQUIRE);
  uint64_t* ack = &this_cpu(tlb_ack);
  if(__atomic_load_n(ack, __ATOMIC_RELAXED) != epoch) {
    uintptr_t cr4;
    asm volatile("mov %%cr4,%0" : "=r"(cr4));
    if(cr4 & (1u << 7)) {
      asm volatile("mov %0,%%cr4; mov %1,%%cr4" : : "r"(cr4 & ~(uintptr_t)(1u << 7)), "r"(cr4) : "memory");
    } else {
      uintptr_t cr3;
      asm volatile("mov %%cr3,%0; mov %0,%%cr3" : "=&r"(cr3) : : "memory");
    }
    __atomic_store_n(ack, epoch, __ATOMIC_RELEASE);
  }
  interrupts_restore(flags);
}

void smp_tlb_interrupt(void) {
  smp_service_tlb();
  apic_send_eoi();
}

void smp_flush_kernel_tlb(void) {
  if(!__atomic_load_n(&tlb_live, __ATOMIC_ACQUIRE)) { return; }
  uint64_t flags = interrupts_save_disable();
  size_t self = smp_current_index();
  uint64_t epoch = __atomic_add_fetch(&tlb_epoch, 1, __ATOMIC_ACQ_REL);
  smp_service_tlb();
  for(size_t i = 0; i < smp_cpu_count(); ++i) {
    struct smp_cpu* cpu = smp_cpu_at(i);
    if(i == self || __atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) != CPU_ONLINE) { continue; }
    uint64_t* ack = &per_cpu(tlb_ack, i);
    if(__atomic_load_n(ack, __ATOMIC_ACQUIRE) >= epoch) { continue; }
    uint64_t start = read_tsc();
    bool sent = false;
    while(__atomic_load_n(ack, __ATOMIC_ACQUIRE) < epoch) {
      if(!sent) { sent = send_ipi(cpu->apic_id, TLB_VECTOR); }
      smp_service_tlb(); // Simultaneous shootdowns can make progress with IF clear.
      if(read_tsc() - start > 5 * tsc_frequency_hz()) { panic("TLB acknowledgement timed out on CPU %zu", i); }
      asm volatile("pause");
    }
  }
  interrupts_restore(flags);
}

bool smp_kick_cpu(size_t index) {
  struct smp_cpu* cpu = smp_cpu_at(index);
  return cpu && __atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) == CPU_ONLINE &&
         send_ipi(cpu->apic_id, IPI_VECTOR);
}

void smp_ipi_received(cpu_state_p frame) {
  struct smp_cpu* cpu = smp_find_cpu(apic_current_processor_id());
  if(cpu) { __atomic_add_fetch(&cpu->ipi_count, 1, __ATOMIC_RELAXED); }
  if(!smp_current_index()) {
    apic_send_eoi();
    proc_switch(frame);
    return;
  }
  // Preempt a running AP task so requests are handled on the dispatcher stack.
  smp_timer_tick(frame);
}

int smp_call_submit(size_t index, struct smp_call* call, void (*fn)(void*), void* argument) {
  struct smp_cpu* cpu = smp_cpu_at(index);
  if(!index || !call || !fn) { return -EINVAL; }
  if(!cpu || __atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) != CPU_ONLINE) { return -ENODEV; }
  if(__atomic_exchange_n(&call->busy, true, __ATOMIC_ACQ_REL)) { return -EBUSY; }
  uint64_t flags = spinlock_lock_irqsave(&cpu->call_lock);
  int result = 0;
  if(!cpu->call_head && !send_ipi(cpu->apic_id, IPI_VECTOR)) {
    result = -EIO;
    __atomic_store_n(&call->busy, false, __ATOMIC_RELEASE);
  } else {
    call->function = fn;
    call->argument = argument;
    call->next = NULL;
    if(cpu->call_tail) { cpu->call_tail->next = call; }
    else { cpu->call_head = call; }
    cpu->call_tail = call;
  }
  spinlock_unlock_irqrestore(&cpu->call_lock, flags);
  return result;
}

static void dispatch_calls(struct smp_cpu* cpu) {
  for(;;) {
    spinlock_lock(&cpu->call_lock);
    struct smp_call* call = cpu->call_head;
    if(call) {
      cpu->call_head = call->next;
      if(!cpu->call_head) { cpu->call_tail = NULL; }
    }
    spinlock_unlock(&cpu->call_lock);
    if(!call) {
      if(smp_schedule_one()) { continue; }
      asm volatile("sti; hlt; cli" ::: "memory");
      continue;
    }
    // Long callbacks can receive remote TLB requests on the dispatcher stack.
    enable_interrupts();
    call->function(call->argument);
    disable_interrupts();
    __atomic_add_fetch(&cpu->calls_completed, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&call->busy, false, __ATOMIC_RELEASE);
  }
}

void smp_ap_idle(struct smp_cpu* cpu) {
  uintptr_t rsp;
  asm volatile("mov %%rsp, %0" : "=r"(rsp));
  cpu->initial_rsp = rsp;
  gdt_initialize_ap(cpu->local_gdt, cpu->stack_top, cpu - smp_cpu_at(0));
  current = NULL; // The AP dispatcher has no running task until it dequeues one.
  idt_load_current();
  cpu_initialize();
  pmm_enable_nx();
  syscall_arch_initialize();
  write_lapic(LAPIC_TIMER_LVT, 1u << 16);
  write_lapic(LAPIC_SVR, SPURIOUS_VECTOR | 0x100);
  enum cpu_state expected = CPU_STARTING;
  if(apic_current_processor_id() != cpu->apic_id || rsp >= cpu->stack_top ||
     rsp < cpu->stack_top - AP_STACK_SIZE ||
     !__atomic_compare_exchange_n(&cpu->state, &expected, CPU_ONLINE, false,
                                  __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    for(;;) { asm volatile("cli; hlt"); }
  }
  dispatch_calls(cpu);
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
  if(!percpu_initialize_static()) { serial_log("SMP CPU-local initialization failed"); return; }
  idt_add_isr(TLB_VECTOR, smp_tlb_entry);
  idt_add_isr(SMP_TIMER_VECTOR, smp_timer_entry);
  idt_add_isr(IPI_VECTOR, smp_ipi_entry);
  idt_add_isr(SPURIOUS_VECTOR, smp_spurious_entry);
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
      start = read_tsc();
      if(send_ipi(cpu->apic_id, IPI_VECTOR)) {
        while(!__atomic_load_n(&cpu->ipi_count, __ATOMIC_ACQUIRE) &&
              read_tsc() - start < tsc_frequency_hz()) { asm volatile("pause"); }
      }
      serial_printf("SMP ipi cpu=%zu received=%lu\n", index,
                    __atomic_load_n(&cpu->ipi_count, __ATOMIC_ACQUIRE));
    } else { serial_printf("SMP startup failed cpu=%zu apic=%u\n", index, cpu->apic_id); }
  }
  __atomic_store_n(&tlb_live, true, __ATOMIC_RELEASE);
}
