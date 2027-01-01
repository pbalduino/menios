#include <kernel/kernel.h>
#include <string.h>
#include <kernel/arch/x86_64/cpu.h>
#include <kernel/arch/x86_64/uaccess.h>
#include <kernel/arch/x86_64/idt.h>
#include <kernel/arch/x86_64/gdt.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/serial.h>

#define CR4_SMEP (1ull << 20)
#define CR4_SMAP (1ull << 21)

static inline uint64_t read_cr0(void) {
  uint64_t value;
  asm volatile("mov %%cr0, %0" : "=r"(value));
  return value;
}

static inline uint64_t read_cr4(void) {
  uint64_t value;
  asm volatile("mov %%cr4, %0" : "=r"(value));
  return value;
}

static inline void write_cr0(uint64_t value) {
  asm volatile("mov %0, %%cr0" :: "r"(value) : "memory");
}

static inline void write_cr4(uint64_t value) {
  asm volatile("mov %0, %%cr4" :: "r"(value) : "memory");
}

void cpu_initialize(void) {
  uint64_t cr0 = read_cr0();
  cr0 &= ~(1ull << 2);  // Clear EM to enable FPU instructions.
  cr0 |= (1ull << 1);   // Set MP to enable WAIT/FWAIT instructions.
  cr0 &= ~(1ull << 3);  // Clear TS to avoid #NM on first use.
  write_cr0(cr0);

  uint64_t cr4 = read_cr4();
  cr4 |= (1ull << 9);   // OSFXSR - enable FXSAVE/FXRSTOR and SSE instructions.
  cr4 |= (1ull << 10);  // OSXMMEXCPT - enable SSE exception support.
  uint32_t regs[4];
  cpu_cpuid(0, 0, regs);
  if(regs[0] >= 7) {
    cpu_cpuid(7, 0, regs);
    if(regs[1] & (1u << 7)) { cr4 |= CR4_SMEP; }
    if(regs[1] & (1u << 20)) {
      asm volatile("clac" ::: "cc", "memory");
      cr4 |= CR4_SMAP;
    }
  }
  write_cr4(cr4);

  asm volatile("fninit");
}

extern const x86_copy_fixup_t __user_fixups_start[], __user_fixups_end[];
extern size_t x86_copy_user_bytes(void* dest, const void* src, size_t n, bool smap);
static DEFINE_PERCPU(x86_copy_window_t*, active_copy);
static uint64_t recovered_copy_faults, unmatched_kernel_faults;

void x86_user_fault_counts(uint64_t* recovered, uint64_t* unmatched) {
  *recovered = __atomic_load_n(&recovered_copy_faults, __ATOMIC_RELAXED);
  *unmatched = __atomic_load_n(&unmatched_kernel_faults, __ATOMIC_RELAXED);
}

size_t cpu_copy_user_bytes(void* dest, const void* src, size_t length, bool to_user) {
  x86_copy_window_t** slot = &this_cpu(active_copy);
  if(!slot || *slot) return length;
  x86_copy_window_t window = {
    .user_start = (uintptr_t)(to_user ? dest : src),
    .kernel_start = (uintptr_t)(to_user ? src : dest),
    .root = read_cr3(), .actor = current, .length = length, .to_user = to_user
  };
  __atomic_store_n(slot, &window, __ATOMIC_RELEASE);
  size_t remaining = x86_copy_user_bytes(dest, src, length, !!(read_cr4() & CR4_SMAP));
  __atomic_store_n(slot, NULL, __ATOMIC_RELEASE);
  return remaining;
}

bool x86_fixup_user_fault(idt_exception_t* regs, uint64_t* trap, uintptr_t cr2) {
  if(trap[2] == KERNEL_CODE_SEGMENT && !(trap[3] & ((1ull << 10) | (1ull << 9)))) {
    for(const x86_copy_fixup_t* entry = __user_fixups_start; entry < __user_fixups_end; ++entry) {
      if(entry->instruction != trap[1]) continue;
      x86_copy_window_t* window = __atomic_load_n(&this_cpu(active_copy), __ATOMIC_ACQUIRE);
      if(x86_copy_fault_matches(window, cr2, trap[0], read_cr3(), current,
                                regs->rsi, regs->rdi, regs->rcx)) {
        trap[1] = entry->cleanup;
        trap[3] &= ~(1ull << 18);
        __atomic_fetch_add(&recovered_copy_faults, 1, __ATOMIC_RELAXED);
        return true;
      }
    }
  }
  __atomic_fetch_add(&unmatched_kernel_faults, 1, __ATOMIC_RELAXED);
  return false;
}

#ifdef MENIOS_UACCESS_SELFTEST
/* Boot fixture, invoked before userspace starts. The private root contains a
 * single user page. Both transfers intentionally end at its unmapped neighbor. */
bool x86_user_copy_selftest(void) {
  uint64_t flags = interrupts_save_disable();
  phys_addr_t original = read_cr3();
  phys_addr_t root = pmm_clone_kernel_address_space();
  phys_addr_t page = root ? pmm_alloc_pages(1) : 0;
  bool mapped = page && pmm_map_page_in_root(root, VM_TEXT_BASE, page, true, true);
  bool ok = false;
  if(mapped) {
    unsigned char* user = (unsigned char*)(VM_TEXT_BASE + PAGE_SIZE - 8);
    unsigned char input[16], output[16] = {0};
    for(unsigned i = 0; i < sizeof(input); ++i) input[i] = 0x30 + i;
    uint64_t before = recovered_copy_faults;
    write_cr3(root);
    size_t left_out = cpu_copy_user_bytes(user, input, sizeof(input), true);
    size_t left_in = cpu_copy_user_bytes(output, user, sizeof(output), false);
    uint64_t after_flags;
    asm volatile("pushfq; popq %0" : "=r"(after_flags));
    ok = left_out == 8 && left_in == 8 && recovered_copy_faults == before + 2 &&
         !(after_flags & ((1ull << 18) | (1ull << 9))) && read_cr3() == root &&
         !memcmp(input, output, 8) && !output[8] && !this_cpu(active_copy) &&
         cpu_copy_user_bytes(output, user, 8, false) == 0;
    write_cr3(original);
    ok = pmm_unmap_page_in_root(root, VM_TEXT_BASE) && ok;
  } else if(page) {
    pmm_free_pages(page, 1);
  }
  if(root) pmm_free_pages(root, 1);
  interrupts_restore(flags);
  return ok;
}
#endif

#ifdef MENIOS_UACCESS_FATAL_SELFTEST
/* Negative boot fixture for a disposable VM. The fault happens at a registered
 * copy instruction in the same private-root layout as the recovery fixture,
 * but without a published copy window. The fixup must reject it, so the
 * kernel reports the fault and halts. Never returns. */
void x86_user_copy_fatal_selftest(void) {
  interrupts_save_disable();
  phys_addr_t root = pmm_clone_kernel_address_space();
  phys_addr_t page = root ? pmm_alloc_pages(1) : 0;
  if(!page || !pmm_map_page_in_root(root, VM_TEXT_BASE, page, true, true)) {
    serial_printf("UACCESS_FATAL_SELFTEST SETUP_FAIL\n");
    halt();
  }
  unsigned char output[16];
  uint64_t recovered, unmatched;
  x86_user_fault_counts(&recovered, &unmatched);
  serial_printf("UACCESS_FATAL_SELFTEST fault=0x%016lx recovered=%lu unmatched=%lu\n",
                (unsigned long)(VM_TEXT_BASE + PAGE_SIZE), (unsigned long)recovered, (unsigned long)unmatched);
  write_cr3(root);
  x86_copy_user_bytes(output, (const void*)(VM_TEXT_BASE + PAGE_SIZE - 8), sizeof(output),
                      !!(read_cr4() & CR4_SMAP));
  serial_printf("UACCESS_FATAL_SELFTEST SURVIVED\n");
  halt();
}
#endif
