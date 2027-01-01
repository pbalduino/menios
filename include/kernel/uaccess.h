#ifndef MENIOS_KERNEL_UACCESS_H
#define MENIOS_KERNEL_UACCESS_H

#include <errno.h>
#include <kernel/proc.h>
#include <kernel/vm_layout.h>

/* A user address is a token until copied. Zero-length operations inspect
 * neither operand. Nonzero transfers require an explicit subject. */
static inline bool uaccess_range(uintptr_t base, size_t size) {
  return !size || (base && base < VM_USER_LIMIT && size <= VM_USER_LIMIT - base);
}
static inline bool uaccess_check(proc_info_p task, const void* address, size_t size, bool write) {
  return !size || (task && uaccess_range((uintptr_t)address, size) &&
                   proc_user_touch_range(task, (uintptr_t)address, size, write));
}
static inline bool uaccess_read(proc_info_p task, void* dest, const void* src, size_t size) {
  return !size || (task && dest && uaccess_range((uintptr_t)src, size) &&
                   proc_user_copy_in(task, dest, (uintptr_t)src, size));
}
static inline bool uaccess_write(proc_info_p task, void* dest, const void* src, size_t size) {
  return !size || (task && src && uaccess_range((uintptr_t)dest, size) &&
                   proc_user_copy_out(task, (uintptr_t)dest, src, size));
}

/* Return the length including NUL and stop at the first terminator. */
static inline int uaccess_string(proc_info_p task, const char* src, char* dest, size_t capacity) {
  uintptr_t start = (uintptr_t)src;
  for(size_t i = 0; i < capacity; ++i) {
    if(i >= INT32_MAX) return -ENAMETOOLONG;
    if(i > UINTPTR_MAX - start || !uaccess_read(task, dest+i, (void*)(start+i), 1)) return -EFAULT;
    if(!dest[i]) return (int)(i+1);
  }
  return -ENAMETOOLONG;
}

static inline bool uaccess_pointer_at(proc_info_p task, const char* const* vector,
                                      size_t index, const char** out) {
  uintptr_t base = (uintptr_t)vector;
  if(index > (UINTPTR_MAX - base)/sizeof(*vector)) return false;
  return uaccess_read(task, out, (void*)(base + index*sizeof(*vector)), sizeof(*out));
}

#endif
