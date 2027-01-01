#ifndef MENIOS_INCLUDE_KERNEL_ARCH_X86_64_CPU_H
#define MENIOS_INCLUDE_KERNEL_ARCH_X86_64_CPU_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

static inline void cpu_cpuid(uint32_t eax, uint32_t ecx, uint32_t* regs) {
#ifdef __x86_64__
  __asm__ volatile("cpuid"
                  : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
                  : "a"(eax), "c"(ecx));
#else
  (void)eax;
  (void)ecx;
  regs[0] = regs[1] = regs[2] = regs[3] = 0;
#endif
}

void cpu_initialize(void);
// The caller validates the user mapping and disables interrupts for the copy.
size_t cpu_copy_user_bytes(void* dest, const void* src, size_t length, bool to_user);

#endif /* MENIOS_INCLUDE_KERNEL_ARCH_X86_64_CPU_H */
