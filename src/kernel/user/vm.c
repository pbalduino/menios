#include <kernel/vm.h>
#include <kernel/mman.h>
#include <errno.h>

#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <kernel/shm.h>
#include <string.h>

static size_t page_align_up(size_t length) {
  if(length == 0) {
    return PAGE_SIZE;
  }
  if(length % PAGE_SIZE == 0) {
    return length;
  }
  return (length / PAGE_SIZE + 1) * PAGE_SIZE;
}

static virt_addr_t align_down(virt_addr_t addr) {
  return addr & ~((virt_addr_t)PAGE_SIZE - 1);
}

static bool mmap_span_fits(virt_addr_t base, size_t length, size_t guard) {
  return length && base >= VM_MMAP_BASE + guard && base < VM_MMAP_LIMIT - guard &&
         length <= VM_MMAP_LIMIT - guard - base;
}

bool vm_map(proc_info_p proc, const vm_map_params_t* params) {
  if(proc == NULL || params == NULL || params->length == 0 ||
     params->length > SIZE_MAX - (PAGE_SIZE - 1) || (params->base & (PAGE_SIZE - 1)) != 0) {
    return false;
  }
  size_t length = page_align_up(params->length);
  if(params->base >= 0x0000800000000000ull || length > 0x0000800000000000ull - params->base) {
    return false;
  }
  uint32_t flags = params->flags | VM_REGION_FLAG_LAZY;
  if(params->type == VM_REGION_MMAP) {
    if(!mmap_span_fits(params->base, length, PAGE_SIZE)) { return false; }
    flags |= VM_REGION_FLAG_GUARDED;
  }
  return vm_region_add(proc, params->base, length, params->type, flags);
}

static bool map_frames(proc_info_p proc, virt_addr_t base, phys_addr_t phys, size_t length,
                       uint32_t flags, vm_backing_t* backing, size_t backing_offset) {
  if(proc == NULL || length == 0) {
    return false;
  }

  virt_addr_t aligned_base = align_down(base);
  size_t offset = (size_t)(base - aligned_base);
  if((phys & (PAGE_SIZE - 1)) != offset) { return false; }
  phys_addr_t aligned_phys = phys - offset;
  if(length > SIZE_MAX - offset - (PAGE_SIZE - 1)) { return false; }
  size_t total_length = length + offset;
  size_t aligned_len = page_align_up(total_length);
  bool shared = (flags & VM_REGION_FLAG_SHARED_FRAMES) != 0;
  if(shared) {
    if(offset || (backing_offset % PAGE_SIZE) || aligned_len - 1 > SIZE_MAX - backing_offset ||
       !vm_backing_page(backing, (backing_offset + aligned_len - 1) / PAGE_SIZE)) { return false; }
  } else if(aligned_len - 1 > UINT64_MAX - aligned_phys) { return false; }

  if(!mmap_span_fits(aligned_base, aligned_len, 0) || vm_range_overlaps(proc, aligned_base, aligned_len)) {
    return false;
  }

  vm_region_t* region = vm_region_add(proc, aligned_base, aligned_len, VM_REGION_MMAP, flags | VM_REGION_FLAG_DEVICE);
  if(!region) { return false; }
  bool writable = (flags & VM_REGION_FLAG_WRITE) != 0;
  bool user = (flags & VM_REGION_FLAG_USER) != 0;
  size_t pages = aligned_len / PAGE_SIZE;

  for(size_t page = 0; page < pages; page++) {
    virt_addr_t vaddr = aligned_base + (page * PAGE_SIZE);
    phys_addr_t paddr = shared ? vm_backing_page(backing, backing_offset / PAGE_SIZE + page)
                               : aligned_phys + page * PAGE_SIZE;
    if(!pmm_map_page_with_permissions(proc->address_space_root, vaddr, paddr, writable, user, !shared)) {
      for(size_t rollback = 0; rollback < page; rollback++) {
        virt_addr_t r_vaddr = aligned_base + (rollback * PAGE_SIZE);
        pmm_remove_mapping_in_root(proc->address_space_root, r_vaddr);
      }
      vm_region_remove(proc, region);
      return false;
    }

    vm_region_note_mapping(region, vaddr, PAGE_SIZE);
  }

  vm_backing_ref(backing);
  region->backing = backing;
  region->backing_offset = backing_offset;
  return true;
}

bool vm_map_physical(proc_info_p proc, virt_addr_t base, phys_addr_t phys, size_t length,
                     uint32_t flags, vm_backing_t* backing) {
  if(flags & VM_REGION_FLAG_SHARED_FRAMES) { return false; }
  return map_frames(proc, base, phys, length, flags, backing, 0);
}

bool vm_map_backing_pages(proc_info_p proc, virt_addr_t base, size_t length, uint32_t flags,
                          vm_backing_t* backing, size_t backing_offset) {
  if(flags & VM_REGION_FLAG_EXEC) { return false; }
  return map_frames(proc, base, 0, length, flags | VM_REGION_FLAG_SHARED_FRAMES, backing, backing_offset);
}

static bool unmap_page(proc_info_p proc, virt_addr_t vaddr) {
  phys_addr_t frame;
  if(!pmm_get_mapping(proc->address_space_root, vaddr, &frame, NULL, NULL)) {
    return false;
  }

  if(!pmm_unmap_page_in_root(proc->address_space_root, vaddr)) {
    return false;
  }

  proc_unregister_user_segment(proc, frame, 1);
  return true;
}

static void detach_region(proc_info_p proc, vm_region_t* region) {
  size_t pages = region->type == VM_REGION_IMAGE_GAP ? 0 : region->length / PAGE_SIZE;
  for(size_t page = 0; page < pages; page++) {
    virt_addr_t vaddr = region->base + page * PAGE_SIZE;
    if(region->type == VM_REGION_IMAGE_SEGMENT) {
      vm_image_detach_page(proc,region,vaddr);
    } else if(region->type == VM_REGION_SHARED || (region->flags & VM_REGION_FLAG_DEVICE)) {
      // Segments and devices own their frames independently of these PTEs.
      pmm_remove_mapping_in_root(proc->address_space_root, vaddr);
    } else {
      unmap_page(proc, vaddr);
    }
  }

  vm_region_remove(proc, region);
}

void vm_unmap_all(proc_info_p proc) {
  vm_region_t* region;
  while((region = vm_region_first(proc))) { detach_region(proc, region); }
}

bool vm_unmap(proc_info_p proc, virt_addr_t base, size_t length) {
  if(proc == NULL || length == 0 || length > SIZE_MAX - (PAGE_SIZE - 1)) {
    return false;
  }

  size_t aligned_len = page_align_up(length);
  virt_addr_t aligned_base = align_down(base);

  vm_region_t* region = vm_region_find(proc, aligned_base);
  if(region == NULL || region->base != aligned_base || region->length != aligned_len) {
    return false;
  }

  detach_region(proc, region);
  return true;
}

bool vm_map_shared(proc_info_p proc,
                   shm_region_t* region,
                   virt_addr_t base,
                   uint32_t flags,
                   bool writable) {
  if(proc == NULL || region == NULL) {
    return false;
  }

  size_t page_count = shm_region_page_count(region);
  if(!page_count || page_count > SIZE_MAX / PAGE_SIZE || (base & (PAGE_SIZE - 1))) {
    return false;
  }

  size_t length = page_count * PAGE_SIZE;
  if(!mmap_span_fits(base, length, 0) || vm_range_overlaps(proc, base, length)) {
    return false;
  }

  vm_region_t* vm_reg = vm_region_add(proc, base, length, VM_REGION_SHARED, flags);
  if(!vm_reg) { return false; }

  bool user = (flags & VM_REGION_FLAG_USER) != 0;

  size_t mapped = 0;
  for(; mapped < page_count; ++mapped) {
    virt_addr_t vaddr = base + (mapped * PAGE_SIZE);
    phys_addr_t phys = shm_region_page(region, mapped);
    if(phys == 0 ||
       !pmm_map_page_in_root(proc->address_space_root, vaddr, phys, writable, user)) {
      break;
    }
    vm_region_note_mapping(vm_reg, vaddr, PAGE_SIZE);
  }

  if(mapped != page_count) {
    for(size_t i = 0; i < mapped; ++i) {
      virt_addr_t vaddr = base + (i * PAGE_SIZE);
      pmm_remove_mapping_in_root(proc->address_space_root, vaddr);
    }
    vm_region_remove(proc, vm_reg);
    return false;
  }

  vm_reg->committed_base = base;
  vm_reg->committed_top = base + length;
  return true;
}

static bool clone_region(proc_info_p dst,
                         proc_info_p src,
                         vm_region_t* region) {
  if(region->type == VM_REGION_SHARED) {
    return true;
  }

  if(region->flags & VM_REGION_FLAG_SHARED_FRAMES) {
    return vm_map_backing_pages(dst, region->base, region->length, region->flags,
                                region->backing, region->backing_offset);
  }

  // Fork preserves the existing private copy of a device view. The child
  // owns its newly allocated pages and does not pin the parent's device.
  uint32_t child_flags = region->flags & ~VM_REGION_FLAG_DEVICE;
  vm_region_t* dst_region = vm_region_add(dst, region->base, region->length, region->type, child_flags);
  if(!dst_region) { return false; }
  if(!vm_region_copy_access(dst_region, region)) { goto rollback; }
  dst_region->image_base = region->image_base;
  dst_region->image_span = region->image_span;
  dst_region->backing = (region->flags & VM_REGION_FLAG_DEVICE) ? NULL : region->backing;
  vm_backing_ref(dst_region->backing);
  dst_region->data_start = region->data_start;
  dst_region->data_length = region->data_length;
  dst_region->backing_offset = region->backing_offset;

  virt_addr_t clone_start = region->committed_base & ~((virt_addr_t)PAGE_SIZE - 1);
  virt_addr_t clone_end = region->committed_top;
  if(clone_end % PAGE_SIZE != 0) {
    clone_end = (clone_end + PAGE_SIZE - 1) & ~((virt_addr_t)PAGE_SIZE - 1);
  }

  if(clone_end <= clone_start) {
    return true;
  }

  size_t pages = (clone_end - clone_start) / PAGE_SIZE;


  for(size_t page = 0; page < pages; page++) {
    virt_addr_t vaddr = clone_start + (page * PAGE_SIZE);
    phys_addr_t src_phys;
    if(!pmm_get_mapping(src->address_space_root, vaddr, &src_phys, NULL, NULL)) {
      continue;
    }

    // Read-only image pages can be refaulted from the same immutable snapshot.
    if(region->type==VM_REGION_IMAGE_SEGMENT && !(region->max_access & VM_REGION_FLAG_WRITE)) { continue; }
    phys_addr_t dst_phys = pmm_alloc_pages(1);
    if(dst_phys == 0) {
      goto rollback;
    }

    memcpy((void*)physical_to_virtual(dst_phys), (void*)physical_to_virtual(src_phys), PAGE_SIZE);

    uint32_t access = vm_region_access(region, vaddr);
    bool writable = (access & VM_REGION_FLAG_WRITE) != 0;
    bool user = (region->flags & VM_REGION_FLAG_USER) && access;
    if(!pmm_map_page_in_root(dst->address_space_root, vaddr, dst_phys, writable, user)) {
      pmm_free_pages(dst_phys, 1);
      goto rollback;
    }

    if((region->flags & VM_REGION_FLAG_LAZY) &&
       !pmm_set_page_executable(dst->address_space_root, vaddr, (access & VM_REGION_FLAG_EXEC) != 0)) {
      pmm_unmap_page_in_root(dst->address_space_root, vaddr);
      goto rollback;
    }

    if(region->type==VM_REGION_IMAGE_SEGMENT) { vm_image_private_copy(); }
    vm_region_note_mapping(dst_region, vaddr, PAGE_SIZE);
    if(!(region->flags & VM_REGION_FLAG_LAZY) && !proc_register_user_segment(dst, dst_phys, 1)) {
      pmm_unmap_page_in_root(dst->address_space_root, vaddr);
      goto rollback;
    }
  }

  dst_region->committed_base = region->committed_base;
  dst_region->committed_top = region->committed_top;
  return true;
rollback:
  vm_unmap(dst, dst_region->base, dst_region->length);
  return false;
}

bool vm_clone(proc_info_p dst, proc_info_p src) {
  if(dst == NULL || src == NULL) {
    return false;
  }

  for(vm_region_t* region = vm_region_first(src); region; region = vm_region_next(region)) {
    if(!clone_region(dst, src, region)) {
      for(vm_region_t* done = vm_region_first(src); done != region; done = vm_region_next(done)) {
        if(done->type != VM_REGION_SHARED) { vm_unmap(dst, done->base, done->length); }
      }
      return false;
    }
  }

  return true;
}

// Snapshot data is ready before we publish any node. Region updates are
// serialized on the BSP. No operation below performs VFS I/O or yields.
static vm_region_t* image_region(proc_info_p owner, virt_addr_t base, size_t span,
                                 virt_addr_t start, size_t length, uint32_t access) {
  vm_region_type_t type = access ? VM_REGION_IMAGE_SEGMENT : VM_REGION_IMAGE_GAP;
  vm_region_t* r = vm_region_add(owner, start, length, type,
                                 access | VM_REGION_FLAG_USER | VM_REGION_FLAG_LAZY);
  if(r) {
    r->image_base = base;
    r->image_span = span;
    r->max_access = access;
  }
  return r;
}

int vm_image_release(proc_info_p owner, virt_addr_t base, size_t span) {
  if(base < PAGE_SIZE) { return -EINVAL; }
  vm_region_t* r = vm_region_find(owner, base - PAGE_SIZE);
  if(!r || r->image_base != base || r->image_span != span) { return -EINVAL; }
  while(r && r->image_base == base) {
    vm_region_t* next = vm_region_next(r);
    detach_region(owner, r);
    r = next;
  }
  return 0;
}

static long image_address(proc_info_p owner, virt_addr_t hint, size_t span,
                          size_t align, bool fixed_executable) {
  virt_addr_t low = fixed_executable ? VM_TEXT_BASE - PAGE_SIZE : owner->mmap_base;
  virt_addr_t high = fixed_executable ? VM_IMAGE_LIMIT : owner->mmap_limit;
  if(high <= low || span > high - low || high - low - span < 2 * PAGE_SIZE) { return -ENOMEM; }
  if(hint) {
    if(hint % align || hint < low + PAGE_SIZE || hint > high - span - PAGE_SIZE) { return -EINVAL; }
    return vm_range_overlaps(owner, hint - PAGE_SIZE, span + 2 * PAGE_SIZE) ? -EEXIST : (long)hint;
  }
  virt_addr_t candidate = (low + PAGE_SIZE + align - 1) & ~(align - 1);
  for(vm_region_t* r = vm_region_first(owner); r; r = vm_region_next(r)) {
    if(vm_region_reserved_top(r) <= candidate - PAGE_SIZE) { continue; }
    if(candidate > high - span - PAGE_SIZE) { return -ENOMEM; }
    if(candidate + span + PAGE_SIZE <= vm_region_reserved_base(r)) { break; }
    candidate = (vm_region_reserved_top(r) + PAGE_SIZE + align - 1) & ~(align - 1);
  }
  return candidate <= high - span - PAGE_SIZE ? (long)candidate : -ENOMEM;
}

long vm_image_map(proc_info_p owner, virt_addr_t hint, size_t span, size_t alignment,
                  const menios_image_segment_t* segments, size_t count,
                  vm_backing_t* backing, bool fixed_executable) {
  if(!owner || !segments || !count || count > MENIOS_IMAGE_MAX_SEGMENTS ||
     !span || span % PAGE_SIZE || alignment < PAGE_SIZE || alignment > VM_MMAP_LIMIT ||
     (alignment & (alignment - 1)) || (fixed_executable && !hint)) { return -EINVAL; }
  long address = image_address(owner, hint, span, alignment, fixed_executable);
  if(address < 0) { return address; }
  virt_addr_t base = address;
  if(!image_region(owner, base, span, base - PAGE_SIZE, PAGE_SIZE, 0)) { return -ENOMEM; }
  size_t cursor = 0;
  int error = -EINVAL;
  for(size_t i = 0; i < count; ++i) {
    const menios_image_segment_t* s = &segments[i];
    size_t start = s->offset & ~(size_t)(PAGE_SIZE - 1);
    if(s->reserved || start < cursor || s->offset >= span || !s->memory_size ||
       s->memory_size > span - s->offset || s->file_size > s->memory_size ||
       (s->file_size && (s->file_offset ^ s->offset) % PAGE_SIZE)) { goto rollback; }
    if(s->prot != PROT_READ && s->prot != (PROT_READ | PROT_WRITE) &&
       s->prot != (PROT_READ | PROT_EXEC)) { error = -EACCES; goto rollback; }
    size_t end = page_align_up(s->offset + s->memory_size);
    if(start > cursor && !image_region(owner, base, span, base + cursor, start - cursor, 0)) {
      error = -ENOMEM; goto rollback;
    }
    vm_region_t* r = image_region(owner, base, span, base + start, end - start, s->prot);
    if(!r) { error = -ENOMEM; goto rollback; }
    if(s->file_size && !vm_region_set_backing(r, backing, base + s->offset, s->file_offset, s->file_size)) {
      goto rollback;
    }
    cursor = end;
  }
  if(!image_region(owner, base, span, base + cursor, span - cursor + PAGE_SIZE, 0)) {
    error = -ENOMEM; goto rollback;
  }
  return address;
rollback:
  vm_image_release(owner, base, span);
  return error;
}
