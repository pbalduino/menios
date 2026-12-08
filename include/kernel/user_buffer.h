#ifndef MENIOS_INCLUDE_KERNEL_USER_BUFFER_H
#define MENIOS_INCLUDE_KERNEL_USER_BUFFER_H

#include <string.h>
#include <kernel/proc.h>
#include <kernel/pmm.h>

// Validate before changing state or consuming a message. touch_range alone does
// not enforce user/write permission on pages that are already mapped.
static inline bool user_buffer_valid(const void* pointer, size_t length, bool write) {
  if(!length) { return true; }
  if(!pointer) { return false; }
  if(!current || !current->user_mode) { return true; }
  uintptr_t start = (uintptr_t)pointer;
  if(start >= (1ull << 47) || length > (1ull << 47) - start ||
     !proc_user_touch_range(current, start, length, write)) {
    return false;
  }
  for(size_t offset = 0; offset < length;) {
    pml4_walk_result_t w = pmm_walk_address(current->address_space_root, start + offset);
    if(!w.pml4_entry || !w.pdpt_entry || !w.pd_entry || !w.pt_entry ||
       !w.pml4_entry->present || !w.pdpt_entry->present || !w.pd_entry->present || !w.pt_entry->present ||
       !w.pml4_entry->user || !w.pdpt_entry->user || !w.pd_entry->user || !w.pt_entry->user ||
       (write && (!w.pml4_entry->writable || !w.pdpt_entry->writable ||
                  !w.pd_entry->writable || !w.pt_entry->writable))) {
      return false;
    }
    size_t step = PAGE_SIZE - ((start + offset) & (PAGE_SIZE - 1));
    offset += step < length - offset ? step : length - offset;
  }
  return true;
}

static inline bool user_buffer_in(void* dest, const void* source, size_t size) {
  if(!user_buffer_valid(source, size, false)) { return false; }
  if(current && current->user_mode) { return proc_user_copy_in(current, dest, (uintptr_t)source, size); }
  memcpy(dest, source, size);
  return true;
}

static inline bool user_buffer_out(void* dest, const void* source, size_t size) {
  if(!user_buffer_valid(dest, size, true)) { return false; }
  if(current && current->user_mode) { return proc_user_copy_out(current, (uintptr_t)dest, source, size); }
  memcpy(dest, source, size);
  return true;
}

#endif
