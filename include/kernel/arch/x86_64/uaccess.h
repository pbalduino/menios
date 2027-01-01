#ifndef MENIOS_X86_UACCESS_H
#define MENIOS_X86_UACCESS_H

#include <types.h>
#include <kernel/vm_layout.h>

typedef struct {
  uintptr_t instruction, cleanup;
} x86_copy_fixup_t;

typedef struct {
  uintptr_t user_start, kernel_start, root;
  const void* actor;
  size_t length;
  bool to_user;
} x86_copy_window_t;

/* The fault must belong to the user operand at the precise REP iteration.
 * The kernel-side operand and the address space must still match as well. */
static inline bool x86_copy_fault_matches(const x86_copy_window_t* window,
    uintptr_t cr2, uint64_t error, uintptr_t root, const void* actor,
    uintptr_t source, uintptr_t dest, size_t remaining) {
  if(!window || !window->actor || window->actor != actor || root != window->root ||
     (error & ~3ull) || !!(error & 2) != window->to_user ||
     !remaining || remaining > window->length || !window->user_start ||
     window->user_start >= VM_USER_LIMIT || window->length > VM_USER_LIMIT - window->user_start)
    return false;
  size_t done = window->length - remaining;
  uintptr_t user = window->to_user ? dest : source;
  uintptr_t kernel = window->to_user ? source : dest;
  return cr2 == user && user == window->user_start + done &&
         kernel == window->kernel_start + done;
}

#ifdef MENIOS_UACCESS_SELFTEST
bool x86_user_copy_selftest(void);
#endif
#ifdef MENIOS_UACCESS_FATAL_SELFTEST
void x86_user_copy_fatal_selftest(void);
#endif
void x86_user_fault_counts(uint64_t* recovered, uint64_t* unmatched);
struct idt_exception_t;
bool x86_fixup_user_fault(struct idt_exception_t* regs, uint64_t* trap, uintptr_t cr2);
#endif
