#include <sys/mount.h>
#include <errno.h>
#include <kernel/mman.h>
#include <kernel/proc.h>
#include <kernel/vm.h>
#include <kernel/vm_region.h>
#include <kernel/pmm.h>
#include <kernel/file.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/smp_scheduler.h>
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
  // Snapshot I/O may block. Select the gap immediately before publication.
  virt_addr_t base;
  int rc = vm_region_place(owner, (virt_addr_t)addr, aligned_len, PAGE_SIZE, &base);
  if(rc) {
    vm_backing_unref(backing);
    current->err_no = -rc;
    return MAP_FAILED;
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
  vm_region_t* region = vm_region_find(owner, base);
  region->max_access = anonymous ? VM_REGION_ACCESS : prot_to_region_flags(prot) & VM_REGION_ACCESS;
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
    owner->mmap_next = next < owner->mmap_limit ? next : owner->mmap_base + PAGE_SIZE;
  }
  current->err_no = 0;
  return (void*)base;
}

int kmprotect(void* addr, size_t length, int prot) {
  virt_addr_t start = (virt_addr_t)addr;
  if(!current || !current->user_mode) { return -EINVAL; }
  if((start & (PAGE_SIZE - 1)) || !length || length > SIZE_MAX - (PAGE_SIZE - 1) ||
     (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC))) { return -EINVAL; }
  if((prot && !(prot & PROT_READ)) || ((prot & PROT_WRITE) && (prot & PROT_EXEC))) { return -EACCES; }
  length = (length + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
  proc_info_p owner = proc_group(current);
  vm_region_t* r = vm_region_find(owner, start);
  if(!r || start < r->base || length > r->length || start - r->base > r->length - length) { return -ENOMEM; }
  if((r->type != VM_REGION_MMAP && r->type != VM_REGION_IMAGE_SEGMENT) || !(r->flags & VM_REGION_FLAG_LAZY) ||
     (r->flags & (VM_REGION_FLAG_DEVICE | VM_REGION_FLAG_SHARED_FRAMES))) { return -EACCES; }
  uint32_t access = prot_to_region_flags(prot) & VM_REGION_ACCESS;
  if(!pmm_enable_nx()) { return -ENOSYS; }
  smp_user_quiesce(owner);
  int rc = vm_region_set_access(r, start, start + length, access);
  if(rc) { return rc; }
  virt_addr_t end = start + length;
  if(end > r->committed_top) { end = r->committed_top; }
  if(start < r->committed_base) { start = r->committed_base; }
  for(; start < end; start += PAGE_SIZE) {
    pmm_protect_present_page(owner->address_space_root, start, prot != PROT_NONE,
                             prot & PROT_WRITE, prot & PROT_EXEC);
  }
  return 0;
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
  if(region && region->image_base) {
    if(region->image_base != base || region->image_span != length) { return -EINVAL; }
    smp_user_quiesce(owner);
    return vm_image_release(owner, base, length);
  }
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

long kmap_file_image(int fd, virt_addr_t hint, size_t span, size_t alignment,
                     const menios_image_segment_t* segments, size_t count) {
  if(!current || !current->user_mode) { return -EINVAL; }
  file_t* file = proc_file_get(current, fd, NULL);
  if(!file) { return -EBADF; }
  struct stat st;
  long rc = vfs_fstat(file,&st);
  if(!rc && (!S_ISREG(st.st_mode) || st.st_size <= 0)) { rc = -ENOEXEC; }
  if(!rc && st.st_size > MENIOS_IMAGE_MAX_FILE) { rc = -EFBIG; }
  if(!rc && ((file->mount_flags & MS_NOEXEC) || !(st.st_mode & 0111))) { rc = -EACCES; }
  vm_backing_t* backing = NULL;
  if(!rc) {
    int error;
    size_t loaded;
    backing = vm_backing_from_file(file, 0, st.st_size, &loaded, &error);
    if(!backing || loaded != (size_t)st.st_size) { rc = error ? -error : -EIO; }
  }
  file_unref(file);
  if(!rc) {
    vm_backing_identify_image(backing,st.st_dev,st.st_ino);
    rc = vm_image_map(proc_group(current), hint, span, alignment, segments, count, backing, false);
  }
  vm_backing_unref(backing);
  return rc;
}
