#include <sys/mount.h>
#include <errno.h>
#include <kernel/mman.h>
#include <kernel/proc.h>
#include <kernel/vm.h>
#include <kernel/vm_region.h>
#include <kernel/pmm.h>
#include <kernel/file.h>
#include <stdint.h>

static uint32_t prot_to_region_flags(int prot) {
  uint32_t flags = VM_REGION_FLAG_USER | VM_REGION_FLAG_LAZY | VM_REGION_FLAG_GUARDED;
  if(prot & PROT_READ) { flags |= VM_REGION_FLAG_READ; }
  if(prot & PROT_WRITE) { flags |= VM_REGION_FLAG_WRITE; }
  if(prot & PROT_EXEC) { flags |= VM_REGION_FLAG_EXEC; }
  return flags;
}

void* kmmap(void* addr, size_t length, int prot, int flags, int fd, off_t offset) {
  if(current == NULL || !current->user_mode) {
    if(current) { current->err_no = ENOSYS; }
    return MAP_FAILED;
  }
  proc_info_p owner = proc_group(current);
  current->err_no = EINVAL;
  bool anonymous = (flags & MAP_ANONYMOUS) != 0;
  if(length == 0 || length > SIZE_MAX - 3 * PAGE_SIZE ||
     (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) ||
     (flags & ~(MAP_ANONYMOUS | MAP_PRIVATE)) || (!anonymous && !(flags & MAP_PRIVATE)) ||
     offset < 0 || (offset & (PAGE_SIZE - 1)) ||
     ((uintptr_t)addr & (PAGE_SIZE - 1))) {
    return MAP_FAILED;
  }
  size_t aligned_len = (length + PAGE_SIZE - 1) & ~((size_t)PAGE_SIZE - 1);
  size_t reserved_len = aligned_len + 2 * PAGE_SIZE;
  virt_addr_t first = owner->mmap_base + PAGE_SIZE;
  virt_addr_t base = addr ? (virt_addr_t)addr : owner->mmap_next;
  if(!addr && (base < first || base >= owner->mmap_limit)) { base = first; }
  current->err_no = ENOMEM;
  bool wrapped = false;
  while(true) {
    if(base < first || base >= owner->mmap_limit ||
       aligned_len + PAGE_SIZE > owner->mmap_limit - base) {
      if(addr || wrapped) { return MAP_FAILED; }
      base = first;
      wrapped = true;
      continue;
    }
    if(!vm_range_overlaps(owner, base - PAGE_SIZE, reserved_len)) { break; }
    if(addr) { current->err_no = EINVAL; return MAP_FAILED; }
    virt_addr_t next = base + PAGE_SIZE;
    for(size_t i = 0; i < owner->vm_region_count; i++) {
      vm_region_t* r = &owner->vm_regions[i];
      if(base - PAGE_SIZE < vm_region_reserved_top(r) &&
         vm_region_reserved_base(r) < base + aligned_len + PAGE_SIZE) {
        next = vm_region_reserved_top(r) + PAGE_SIZE;
        break;
      }
    }
    base = next;
  }

  vm_backing_t* backing = NULL;
  size_t data_length = 0;
  if(!anonymous) {
    file_t* file = proc_file_get(current, fd, NULL);
    if(file == NULL) { current->err_no = EBADF; return MAP_FAILED; }
    if((prot & PROT_EXEC) && (file->mount_flags & MS_NOEXEC)) {
      file_unref(file);
      current->err_no = EACCES;
      return MAP_FAILED;
    }
    int error;
    backing = vm_backing_from_file(file, (size_t)offset, length, &data_length, &error);
    file_unref(file);
    if(backing == NULL) { current->err_no = error; return MAP_FAILED; }
  }
  vm_map_params_t params = {
    .base = base, .length = aligned_len,
    .flags = prot_to_region_flags(prot), .type = VM_REGION_MMAP
  };
  if(!vm_map(owner, &params)) {
    vm_backing_unref(backing);
    current->err_no = ENOMEM;
    return MAP_FAILED;
  }
  if(backing != NULL) {
    bool ok = vm_region_set_backing(vm_region_find(owner, base), backing, base, 0, data_length);
    vm_backing_unref(backing);
    if(!ok) {
      vm_unmap(owner, base, aligned_len);
      current->err_no = EINVAL;
      return MAP_FAILED;
    }
  }
  if(!addr) {
    virt_addr_t next = base + aligned_len + 2 * PAGE_SIZE;
    owner->mmap_next = next < owner->mmap_limit ? next : first;
  }
  current->err_no = 0;
  return (void*)base;
}

int kmunmap(void* addr, size_t len) {
  if(current == NULL || !current->user_mode || addr == NULL || len == 0 ||
     len > SIZE_MAX - (PAGE_SIZE - 1) || ((uintptr_t)addr & (PAGE_SIZE - 1))) {
    if(current) { current->err_no = EINVAL; }
    return -EINVAL;
  }
  proc_info_p owner = proc_group(current);
  virt_addr_t base = (virt_addr_t)addr;
  size_t length = (len + PAGE_SIZE - 1) & ~((size_t)PAGE_SIZE - 1);
  vm_region_t* region = vm_region_find(owner, base);
  if(region == NULL || region->base != base || region->type != VM_REGION_MMAP || region->length != length) {
    current->err_no = EINVAL;
    return -EINVAL;
  }
  size_t guards = (region->flags & VM_REGION_FLAG_GUARDED) ? 2 * PAGE_SIZE : 0;
  if(!vm_unmap(owner, base, length)) {
    current->err_no = EFAULT;
    return -EFAULT;
  }
  if(base + length + guards == owner->mmap_next) { owner->mmap_next = base; }
  current->err_no = 0;
  return 0;
}
