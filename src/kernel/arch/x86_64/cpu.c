#include <kernel/arch/x86_64/cpu.h>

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

void cpu_copy_user_bytes(void* dest, const void* src, size_t length) {
  if(read_cr4() & CR4_SMAP) {
    asm volatile("stac\n\trep movsb\n\tclac"
                 : "+D"(dest), "+S"(src), "+c"(length) :: "memory", "cc");
  } else {
    asm volatile("rep movsb" : "+D"(dest), "+S"(src), "+c"(length) :: "memory");
  }
}
