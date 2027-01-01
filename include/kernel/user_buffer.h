#ifndef MENIOS_INCLUDE_KERNEL_USER_BUFFER_H
#define MENIOS_INCLUDE_KERNEL_USER_BUFFER_H

#include <string.h>
#include <kernel/uaccess.h>
#include <kernel/pmm.h>

/* File/socket operations also have kernel-only callers. Only that existing
 * context admits trusted kernel buffers. Syscall entries use uaccess directly. */
static inline bool user_buffer_valid(const void* ptr, size_t size, bool write) {
  if(!size) return true;
  if(!ptr) return false;
  return !current || !current->user_mode || uaccess_check(current, ptr, size, write);
}
static inline bool user_buffer_in(void* dest, const void* src, size_t size) {
  if(!size) return true;
  if(!dest || !src) return false;
  if(current && current->user_mode) return uaccess_read(current, dest, src, size);
  memcpy(dest, src, size);
  return true;
}
static inline bool user_buffer_out(void* dest, const void* src, size_t size) {
  if(!size) return true;
  if(!dest || !src) return false;
  if(current && current->user_mode) return uaccess_write(current, dest, src, size);
  memcpy(dest, src, size);
  return true;
}
#endif
