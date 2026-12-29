#include <kernel/vm_region.h>
#include <kernel/heap.h>
#include <kernel/file.h>
#include <errno.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <string.h>

#ifndef CONFIG_DEBUG_VM_FAULT
#define CONFIG_DEBUG_VM_FAULT 0
#endif

struct vm_backing {
  size_t refs;
  size_t length;
  phys_addr_t owned_phys;
  size_t owned_pages;
  uint8_t bytes[];
};

vm_backing_t* vm_backing_take_pages(phys_addr_t phys, size_t pages) {
  if(!phys || !pages) { return NULL; }
  vm_backing_t* backing = kmalloc(sizeof(*backing));
  if(backing) { *backing = (vm_backing_t){.refs=1, .owned_phys=phys, .owned_pages=pages}; }
  return backing;
}

vm_backing_t* vm_backing_create(const void* bytes, size_t length) {
  if(bytes == NULL || length == 0 || length > SIZE_MAX - sizeof(vm_backing_t)) {
    return NULL;
  }
  vm_backing_t* backing = kmalloc(sizeof(*backing) + length);
  if(backing != NULL) {
    *backing = (vm_backing_t){.refs=1, .length=length};
    memcpy(backing->bytes, bytes, length);
  }
  return backing;
}

vm_backing_t* vm_backing_from_file(file_t* file, size_t offset, size_t length,
                                  size_t* data_length, int* error) {
  *error = EINVAL;
  if(file == NULL) { *error = EBADF; return NULL; }
  if(length == 0) { return NULL; }
  if(!(file->mode & FILE_MODE_READ)) { *error = EACCES; return NULL; }
  if(file->ops == NULL || file->ops->stat == NULL || file->ops->read_at == NULL) {
    *error = ENOSYS;
    return NULL;
  }
  struct stat st;
  int rc = file->ops->stat(file, &st);
  if(rc < 0) { *error = -rc; return NULL; }
  if(!S_ISREG(st.st_mode) || st.st_size < 0 || offset >= (size_t)st.st_size) { return NULL; }
  size_t available = (size_t)st.st_size - offset;
  // Whole pages beyond EOF are unsupported; only the final partial page is zero-filled.
  if(available > SIZE_MAX - (PAGE_SIZE - 1) ||
     length > ((available + PAGE_SIZE - 1) & ~((size_t)PAGE_SIZE - 1))) {
    return NULL;
  }
  size_t bytes = length < available ? length : available;
  if(bytes > SIZE_MAX - sizeof(vm_backing_t)) { return NULL; }
  vm_backing_t* backing = kmalloc(sizeof(*backing) + bytes);
  if(backing == NULL) { *error = ENOMEM; return NULL; }
  *backing = (vm_backing_t){.refs=1, .length=bytes};
  size_t done = 0;
  while(done < bytes) {
    int64_t got = file->ops->read_at(file, backing->bytes + done, bytes - done, offset + done);
    if(got <= 0 || (uint64_t)got > bytes - done) {
      *error = got < 0 ? (int)-got : EIO;
      kfree(backing);
      return NULL;
    }
    done += (size_t)got;
  }
  *data_length = bytes;
  *error = 0;
  return backing;
}

bool vm_backing_is_mapped(vm_backing_t* backing) {
  return backing && __atomic_load_n(&backing->refs, __ATOMIC_ACQUIRE) > 1;
}

void vm_backing_ref(vm_backing_t* backing) {
  if(backing != NULL) {
    __atomic_fetch_add(&backing->refs, 1, __ATOMIC_RELAXED);
  }
}

void vm_backing_unref(vm_backing_t* backing) {
  if(backing != NULL && __atomic_fetch_sub(&backing->refs, 1, __ATOMIC_ACQ_REL) == 1) {
    if(backing->owned_pages) { pmm_free_pages(backing->owned_phys, backing->owned_pages); }
    kfree(backing);
  }
}

bool vm_region_set_backing(vm_region_t* region, vm_backing_t* backing,
                          virt_addr_t start, size_t offset, size_t length) {
  if(region == NULL || backing == NULL || region->backing != NULL ||
     start < region->base || start - region->base > region->length ||
     length > region->length - (start - region->base) ||
     offset > backing->length || length > backing->length - offset ||
     region->type == VM_REGION_GUARD) {
    return false;
  }
  vm_backing_ref(backing);
  region->backing = backing;
  region->data_start = start;
  region->backing_offset = offset;
  region->data_length = length;
  region->flags |= VM_REGION_FLAG_LAZY;
  return true;
}

virt_addr_t vm_region_reserved_base(const vm_region_t* region) {
  return region->base - ((region->flags & VM_REGION_FLAG_GUARDED) ? PAGE_SIZE : 0);
}

virt_addr_t vm_region_reserved_top(const vm_region_t* region) {
  return region->base + region->length + ((region->flags & VM_REGION_FLAG_GUARDED) ? PAGE_SIZE : 0);
}

bool vm_region_is_guard(const vm_region_t* region, virt_addr_t address) {
  return region->type == VM_REGION_GUARD || address < region->base || address - region->base >= region->length;
}

bool vm_region_add(proc_info_p proc, virt_addr_t base, size_t length,
                   vm_region_type_t type, uint32_t flags) {
  if(proc == NULL || length == 0 || base > UINT64_MAX - length ||
     (unsigned)type >= VM_REGION_TYPE_COUNT || proc->vm_region_count >= PROC_MAX_VM_REGIONS) {
    return false;
  }
  size_t guard = (flags & VM_REGION_FLAG_GUARDED) ? PAGE_SIZE : 0;
  if(base < guard || base + length > UINT64_MAX - guard) {
    return false;
  }
  for(size_t i = 0; i < proc->vm_region_count; i++) {
    const vm_region_t* other = &proc->vm_regions[i];
    if(base - guard < vm_region_reserved_top(other) && vm_region_reserved_base(other) < base + length + guard) {
      return false;
    }
  }
  vm_region_t* region = &proc->vm_regions[proc->vm_region_count++];
  memset(region, 0, sizeof(*region));
  region->base = base;
  region->length = length;
  region->type = type;
  region->flags = flags;
  region->committed_base = (flags & VM_REGION_FLAG_GROW_DOWN) ? base + length : base;
  region->committed_top = region->committed_base;
  return true;
}

vm_region_t* vm_region_find(proc_info_p proc, virt_addr_t address) {
  if(proc == NULL) {
    return NULL;
  }
  for(size_t i = 0; i < proc->vm_region_count; i++) {
    vm_region_t* region = &proc->vm_regions[i];
    if(address >= vm_region_reserved_base(region) && address < vm_region_reserved_top(region)) {
      return region;
    }
  }
  return NULL;
}

bool vm_region_note_mapping(vm_region_t* region, virt_addr_t base, size_t length) {
  if(region == NULL || length == 0 || base > UINT64_MAX - length) {
    return false;
  }
  if(region->committed_pages == 0 || base < region->committed_base) {
    region->committed_base = base;
  }
  if(base + length > region->committed_top) {
    region->committed_top = base + length;
  }
  region->committed_pages += (length + PAGE_SIZE - 1) / PAGE_SIZE;
  return true;
}

static void trace_fault(proc_info_p proc, vm_region_t* region, virt_addr_t address,
                        bool write, bool execute, const char* decision) {
#if CONFIG_DEBUG_VM_FAULT
  serial_printf("vm_fault: pid=%u addr=%lx access=%s type=%u decision=%s\n",
                proc->pid, address, execute ? "execute" : write ? "write" : "read",
                region ? (unsigned)region->type : (unsigned)VM_REGION_TYPE_COUNT, decision);
#else
  (void)proc; (void)region; (void)address; (void)write; (void)execute; (void)decision;
#endif
}

bool vm_region_handle_fault(proc_info_p proc, virt_addr_t address,
                            bool present, bool write, bool user, bool execute) {
  if(proc == NULL || !user) {
    return false;
  }
  vm_region_t* region = vm_region_find(proc, address);
  if(region == NULL) {
    proc->vm_fault_stats.invalid_faults++;
    trace_fault(proc, region, address, write, execute, "invalid");
    return false;
  }
  if(vm_region_is_guard(region, address)) {
    proc->vm_fault_stats.guard_hits++;
    trace_fault(proc, region, address, write, execute, "guard");
    return false;
  }
  uint32_t access = execute ? VM_REGION_FLAG_EXEC : write ? VM_REGION_FLAG_WRITE : VM_REGION_FLAG_READ;
  if(present || !(region->flags & VM_REGION_FLAG_USER) || !(region->flags & access)) {
    proc->vm_fault_stats.protection_faults++;
    trace_fault(proc, region, address, write, execute, "protection");
    return false;
  }
  if(!(region->flags & (VM_REGION_FLAG_LAZY | VM_REGION_FLAG_GROW_DOWN | VM_REGION_FLAG_GROW_UP))) {
    proc->vm_fault_stats.invalid_faults++;
    return false;
  }
  virt_addr_t page = address & ~((virt_addr_t)PAGE_SIZE - 1);
  phys_addr_t existing;
  // Bounds are only a summary: sparse regions can have holes inside them.
  // A non-present fault on an already mapped page must never loop forever.
  if(pmm_get_mapping(proc->address_space_root, page, &existing, NULL, NULL)) {
    proc->vm_fault_stats.invalid_faults++;
    return false;
  }
  phys_addr_t phys = pmm_alloc_pages(1);
  if(phys == 0) {
    proc->vm_fault_stats.allocation_failures++;
    trace_fault(proc, region, address, write, execute, "oom");
    return false;
  }
  uint8_t* dest = (uint8_t*)physical_to_virtual(phys);
  memset(dest, 0, PAGE_SIZE);
  if(region->backing != NULL) {
    virt_addr_t start = page > region->data_start ? page : region->data_start;
    virt_addr_t end = page + PAGE_SIZE;
    virt_addr_t data_end = region->data_start + region->data_length;
    if(end > data_end) {
      end = data_end;
    }
    if(start < end) {
      memcpy(dest + (start - page),
             region->backing->bytes + region->backing_offset + (start - region->data_start), end - start);
    }
  }
  bool lazy = (region->flags & VM_REGION_FLAG_LAZY) != 0;
  if(!pmm_map_page_with_permissions(proc->address_space_root, page, phys,
                                    (region->flags & VM_REGION_FLAG_WRITE) != 0, true,
                                    !lazy || (region->flags & VM_REGION_FLAG_EXEC))) {
    pmm_free_pages(phys, 1);
    proc->vm_fault_stats.allocation_failures++;
    return false;
  }
  if(!lazy && !proc_register_user_segment(proc, phys, 1)) {
    // PMM unmap owns the frame release; do not free it again.
    pmm_unmap_page_in_root(proc->address_space_root, page);
    proc->vm_fault_stats.allocation_failures++;
    return false;
  }
  vm_region_note_mapping(region, page, PAGE_SIZE);
  proc->vm_fault_stats.allocated[region->type]++;
  trace_fault(proc, region, address, write, execute, "allocated");
  return true;
}

bool vm_region_handle_page_fault(proc_info_p proc, virt_addr_t address,
                                 bool present, bool write, bool user) {
  return vm_region_handle_fault(proc, address, present, write, user, false);
}
