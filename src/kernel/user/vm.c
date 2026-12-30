#include <kernel/vm.h>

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

bool vm_range_overlaps(proc_info_p proc, virt_addr_t base, size_t length) {
  if(proc == NULL || length == 0) {
    return false;
  }

  if(base > UINT64_MAX - length) {
    return true;
  }
  virt_addr_t end = base + length;
  for(size_t i = 0; i < proc->vm_region_count; i++) {
    vm_region_t* region = &proc->vm_regions[i];
    virt_addr_t region_base = vm_region_reserved_base(region);
    virt_addr_t region_end = vm_region_reserved_top(region);
    if(!(end <= region_base || base >= region_end)) {
      return true;
    }
  }
  return false;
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

  if(!vm_region_add(proc, aligned_base, aligned_len, VM_REGION_MMAP, flags | VM_REGION_FLAG_DEVICE)) {
    return false;
  }

  vm_region_t* region = &proc->vm_regions[proc->vm_region_count - 1];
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
      proc->vm_region_count--;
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

bool vm_unmap(proc_info_p proc, virt_addr_t base, size_t length) {
  if(proc == NULL || length == 0) {
    return false;
  }

  size_t aligned_len = page_align_up(length);
  virt_addr_t aligned_base = align_down(base);

  vm_region_t* region = vm_region_find(proc, aligned_base);
  if(region == NULL || region->base != aligned_base || region->length != aligned_len) {
    return false;
  }

  size_t pages = aligned_len / PAGE_SIZE;
  for(size_t page = 0; page < pages; page++) {
    virt_addr_t vaddr = aligned_base + (page * PAGE_SIZE);
    if(region->type == VM_REGION_SHARED || (region->flags & VM_REGION_FLAG_DEVICE)) {
      // Segments and devices own their frames independently of these PTEs.
      pmm_remove_mapping_in_root(proc->address_space_root, vaddr);
    } else {
      unmap_page(proc, vaddr);
    }
  }

  // Remove region by shifting array entry
  vm_backing_unref(region->backing);
  for(size_t i = 0; i < proc->vm_region_count; i++) {
    if(&proc->vm_regions[i] == region) {
      for(size_t j = i + 1; j < proc->vm_region_count; j++) {
        proc->vm_regions[j - 1] = proc->vm_regions[j];
      }
      proc->vm_region_count--;
      break;
    }
  }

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

  if(!vm_region_add(proc, base, length, VM_REGION_SHARED, flags)) {
    return false;
  }

  vm_region_t* vm_reg = vm_region_find(proc, base);
  if(vm_reg == NULL) {
    if(proc->vm_region_count > 0) {
      proc->vm_region_count--;
    }
    return false;
  }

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
    for(size_t idx = 0; idx < proc->vm_region_count; ++idx) {
      if(&proc->vm_regions[idx] == vm_reg) {
        for(size_t j = idx + 1; j < proc->vm_region_count; ++j) {
          proc->vm_regions[j - 1] = proc->vm_regions[j];
        }
        proc->vm_region_count--;
        break;
      }
    }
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
  if(!vm_region_add(dst, region->base, region->length, region->type, child_flags)) {
    return false;
  }

  vm_region_t* dst_region = vm_region_find(dst, region->base);
  if(dst_region == NULL) {
    return false;
  }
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
  bool writable = (region->flags & VM_REGION_FLAG_WRITE) != 0;
  bool user = (region->flags & VM_REGION_FLAG_USER) != 0;

  for(size_t page = 0; page < pages; page++) {
    virt_addr_t vaddr = clone_start + (page * PAGE_SIZE);
    phys_addr_t src_phys;
    if(!pmm_get_mapping(src->address_space_root, vaddr, &src_phys, NULL, NULL)) {
      continue;
    }

    phys_addr_t dst_phys = pmm_alloc_pages(1);
    if(dst_phys == 0) {
      return false;
    }

    memcpy((void*)physical_to_virtual(dst_phys), (void*)physical_to_virtual(src_phys), PAGE_SIZE);

    if(!pmm_map_page_in_root(dst->address_space_root, vaddr, dst_phys, writable, user)) {
      pmm_free_pages(dst_phys, 1);
      return false;
    }

    if((region->flags & VM_REGION_FLAG_LAZY) &&
       !pmm_set_page_executable(dst->address_space_root, vaddr, (region->flags & VM_REGION_FLAG_EXEC) != 0)) {
      pmm_unmap_page_in_root(dst->address_space_root, vaddr);
      return false;
    }

    vm_region_note_mapping(dst_region, vaddr, PAGE_SIZE);
    if(!(region->flags & VM_REGION_FLAG_LAZY) && !proc_register_user_segment(dst, dst_phys, 1)) {
      pmm_unmap_page_in_root(dst->address_space_root, vaddr);
      return false;
    }
  }

  dst_region->committed_base = region->committed_base;
  dst_region->committed_top = region->committed_top;
  return true;
}

bool vm_clone(proc_info_p dst, proc_info_p src) {
  if(dst == NULL || src == NULL) {
    return false;
  }

  for(size_t i = 0; i < src->vm_region_count; i++) {
    vm_region_t* region = &src->vm_regions[i];
    if(!clone_region(dst, src, region)) {
      return false;
    }
  }

  return true;
}
