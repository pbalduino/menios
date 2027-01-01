#include <kernel/spinlock.h>
#include <kernel/allocator_metrics.h>
#include <kernel/smp.h>
#include <kernel/smp_scheduler.h>
#include <boot/limine.h>

#include <kernel/console.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <kernel/msr.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t page_bitmap[PAGE_BITMAP_SIZE];
#define PMM_BITMAP_LIMIT ((uint64_t)PAGE_BITMAP_SIZE * PAGE_ROW_SIZE)
static uintptr_t kernel_offset;
static spinlock_t bitmap_lock;
static spinlock_t table_lock;

// A page-table walk must finish before another CPU can detach and free its
// intermediate tables. Page-table updates can reserve frames under this lock.
static uint64_t tables_acquire(void) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&table_lock);
  return flags;
}

static void tables_release(uint64_t flags) {
  spinlock_unlock(&table_lock);
  interrupts_restore(flags);
}
#ifndef MENIOS_KERNEL
static uintptr_t test_root;
#endif
static phys_addr_t kernel_cr3_phys = 0;
static size_t pmm_total_usable_pages = 0;
static size_t pmm_free_page_count = 0;

static inline void invlpg(void* addr) {
#if defined(MENIOS_KERNEL) && defined(__x86_64__) && !defined(MENIOS_HOST_TEST)
  asm volatile("invlpg (%0)" : : "r"(addr) : "memory");
#else
  (void)addr;
#endif
}

static void invalidate_mapping(virt_addr_t address) {
  invlpg((void*)address);
#if defined(MENIOS_KERNEL) && !defined(MENIOS_HOST_TEST)
  // Peers may be executing either a shared process root or the kernel root.
  if((address >> 63) || smp_has_remote_users()) { smp_flush_kernel_tlb(); }
#endif
}

static volatile struct limine_hhdm_request hhdm_request = {
  .id = LIMINE_HHDM_REQUEST,
  .revision = 0
};

static volatile struct limine_memmap_request memmap_request = {
  .id = LIMINE_MEMMAP_REQUEST,
  .revision = 0
};

static char* mem_type[8] = {
  "Usable",
  "Reserved",
  "ACPI reclaimable",
  "ACPI NVS",
  "Bad memory",
  "Bootloader reclaimable",
  "Kernel and modules",
  "Framebuffer"
};

virt_addr_t physical_to_virtual(phys_addr_t physical_address) {
  return physical_address + kernel_offset;
}

static inline phys_addr_t page_base_address(uint64_t entry_field) {
  return (phys_addr_t)(entry_field << 12);
}

static uintptr_t active_root(void) {
#ifdef MENIOS_KERNEL
  return kernel_cr3_phys ? physical_to_virtual(read_cr3()) : 0;
#else
  return test_root;
#endif
}

static phys_addr_t virtual_to_physical_locked(virt_addr_t virtual_address) {
  const phys_addr_t one_gig = (phys_addr_t)1 << 30;
  const phys_addr_t two_meg = (phys_addr_t)1 << 21;

  uintptr_t cr3_vaddr = active_root();
  if(cr3_vaddr == 0) {
    if(kernel_offset && virtual_address >= kernel_offset) {
      return virtual_address - kernel_offset;
    }
    return PHYS_ADDR_INVALID;
  }

  pml4_t* pml4 = (pml4_t*)cr3_vaddr;
  uint16_t pml4_index = (virtual_address >> 39) & 0x1ff;
  page_map_l4_entry_t pml4_entry = pml4->entries[pml4_index];

  if(!pml4_entry.present || pml4_entry.large_page) {
    return PHYS_ADDR_INVALID;
  }

  page_directory_pointer_t* pdpt =
    (page_directory_pointer_t*)physical_to_virtual(page_base_address(pml4_entry.page_directory_base));

  uint16_t pdpt_index = (virtual_address >> 30) & 0x1ff;
  page_directory_pointer_entry_t pdpt_entry = pdpt->entries[pdpt_index];

  if(!pdpt_entry.present) {
    return PHYS_ADDR_INVALID;
  }

  if(pdpt_entry.large_page) {
    phys_addr_t base = page_base_address(pdpt_entry.page_directory_base);
    return (base & ~(one_gig - 1)) | (virtual_address & (one_gig - 1));
  }

  page_directory_t* pd =
    (page_directory_t*)physical_to_virtual(page_base_address(pdpt_entry.page_directory_base));

  uint16_t pd_index = (virtual_address >> 21) & 0x1ff;
  page_directory_entry_t pd_entry = pd->entries[pd_index];

  if(!pd_entry.present) {
    return PHYS_ADDR_INVALID;
  }

  if(pd_entry.large_page) {
    phys_addr_t base = page_base_address(pd_entry.page_table_base);
    return (base & ~(two_meg - 1)) | (virtual_address & (two_meg - 1));
  }

  page_table_t* pt =
    (page_table_t*)physical_to_virtual(page_base_address(pd_entry.page_table_base));

  uint16_t pt_index = (virtual_address >> 12) & 0x1ff;
  page_table_entry_t pt_entry = pt->entries[pt_index];

  if(!pt_entry.present) {
    return PHYS_ADDR_INVALID;
  }

  phys_addr_t base = page_base_address(pt_entry.frame);
  return (base & ~((phys_addr_t)PAGE_SIZE - 1)) | (virtual_address & (PAGE_SIZE - 1));
}

phys_addr_t virtual_to_physical(virt_addr_t virtual_address) {
  uint64_t flags = tables_acquire();
  phys_addr_t result = virtual_to_physical_locked(virtual_address);
  tables_release(flags);
  return result;
}

uintptr_t read_cr2() {
#ifdef __x86_64__
  uintptr_t value;
  asm volatile("movq %%cr2, %0" : "=r" (value));
  return value;
#else
  return 0;
#endif
}

static void set_page_free(uintptr_t physical_address) {
  if(physical_address >= PMM_BITMAP_LIMIT) { return; }
  size_t page_number = physical_address / PAGE_SIZE;
  size_t index = page_number / (sizeof(uint64_t) * 8);
  size_t bit_position = page_number % (sizeof(uint64_t) * 8);
  uint64_t mask = (1UL << bit_position);
  if(page_bitmap[index] & mask) {
    page_bitmap[index] &= ~mask;
    pmm_free_page_count++;
  }
}

static bool mark_intermediate_user(virt_addr_t vaddr,
                                   page_directory_pointer_t** out_pdpt,
                                   page_directory_entry_t** out_pd_entry,
                                   page_table_entry_t** out_pt_entry) {
  uintptr_t cr3_vaddr = active_root();
  if(cr3_vaddr == 0) {
    return false;
  }

  pml4_t* pml4 = (pml4_t*)cr3_vaddr;
  uint16_t pml4_index = (vaddr >> 39) & 0x1ff;
  page_map_l4_entry_t* pml4_entry = &pml4->entries[pml4_index];
  if(!pml4_entry->present) {
    return false;
  }
  pml4_entry->user = 1;

  page_directory_pointer_t* pdpt = (page_directory_pointer_t*)physical_to_virtual(pml4_entry->page_directory_base << 12);
  uint16_t pdpt_index = (vaddr >> 30) & 0x1ff;
  page_directory_pointer_entry_t* pdpt_entry = &pdpt->entries[pdpt_index];
  if(!pdpt_entry->present) {
    return false;
  }
  pdpt_entry->user = 1;

  if(out_pdpt) {
    *out_pdpt = pdpt;
  }

  if(pdpt_entry->large_page) {
    if(out_pd_entry) {
      *out_pd_entry = NULL;
    }
    if(out_pt_entry) {
      *out_pt_entry = NULL;
    }
    return true;
  }

  page_directory_t* pd = (page_directory_t*)physical_to_virtual(pdpt_entry->page_directory_base << 12);
  uint16_t pd_index = (vaddr >> 21) & 0x1ff;
  page_directory_entry_t* pd_entry = &pd->entries[pd_index];
  if(!pd_entry->present) {
    return false;
  }
  pd_entry->user = 1;

  if(out_pd_entry) {
    *out_pd_entry = pd_entry;
  }

  if(pd_entry->large_page) {
    if(out_pt_entry) {
      *out_pt_entry = NULL;
    }
    return true;
  }

  page_table_t* pt = (page_table_t*)physical_to_virtual(pd_entry->page_table_base << 12);
  uint16_t pt_index = (vaddr >> 12) & 0x1ff;
  page_table_entry_t* pt_entry = &pt->entries[pt_index];
  if(!pt_entry->present) {
    return false;
  }

  if(out_pt_entry) {
    *out_pt_entry = pt_entry;
  }

  return true;
}

static void clear_kernel_user_permissions(phys_addr_t root_phys) {
  if(root_phys == 0) {
    return;
  }

  pml4_t* pml4 = (pml4_t*)physical_to_virtual(root_phys);

  for(size_t pml4_index = 256; pml4_index < 512; pml4_index++) {
    page_map_l4_entry_t* pml4_entry = &pml4->entries[pml4_index];
    if(!pml4_entry->present) {
      continue;
    }

    pml4_entry->user = 0;

    page_directory_pointer_t* pdpt = (page_directory_pointer_t*)physical_to_virtual(pml4_entry->page_directory_base << 12);
    for(size_t pdpt_index = 0; pdpt_index < 512; pdpt_index++) {
      page_directory_pointer_entry_t* pdpt_entry = &pdpt->entries[pdpt_index];
      if(!pdpt_entry->present) {
        continue;
      }

      pdpt_entry->user = 0;
      if(pdpt_entry->large_page) {
        continue;
      }

      page_directory_t* pd = (page_directory_t*)physical_to_virtual(pdpt_entry->page_directory_base << 12);
      for(size_t pd_index = 0; pd_index < 512; pd_index++) {
        page_directory_entry_t* pd_entry = &pd->entries[pd_index];
        if(!pd_entry->present) {
          continue;
        }

        pd_entry->user = 0;
        if(pd_entry->large_page) {
          continue;
        }

        page_table_t* pt = (page_table_t*)physical_to_virtual(pd_entry->page_table_base << 12);
        for(size_t pt_index = 0; pt_index < 512; pt_index++) {
          page_table_entry_t* pt_entry = &pt->entries[pt_index];
          if(!pt_entry->present) {
            continue;
          }
          pt_entry->user = 0;
        }
      }
    }
  }
}

static bool pmm_mark_page_user_locked(virt_addr_t vaddr) {
  page_directory_pointer_t* pdpt = NULL;
  page_directory_entry_t* pd_entry = NULL;
  page_table_entry_t* pt_entry = NULL;

  if(!mark_intermediate_user(vaddr, &pdpt, &pd_entry, &pt_entry)) {
    return false;
  }

  if(pt_entry) {
    pt_entry->user = 1;
  }

  invalidate_mapping(vaddr);
  return true;
}

bool pmm_mark_page_user(virt_addr_t vaddr) {
  uint64_t flags = tables_acquire();
  bool result = pmm_mark_page_user_locked(vaddr);
  tables_release(flags);
  return result;
}

bool pmm_mark_range_user(virt_addr_t start, size_t size) {
  if(size == 0) {
    return true;
  }

  virt_addr_t aligned = start & ~((virt_addr_t)PAGE_SIZE - 1);
  virt_addr_t end = start + size;

  for(virt_addr_t addr = aligned; addr < end; addr += PAGE_SIZE) {
    if(!pmm_mark_page_user(addr)) {
      return false;
    }
  }

  return true;
}

bool pmm_enable_nx(void) {
#ifndef MENIOS_HOST_TEST
  uint64_t efer = msr_read(IA32_EFER);
  if(efer & (1ull << 11)) { return true; }
  uint32_t a, b, c, d;
  asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000u), "c"(0));
  if(a < 0x80000001u) { return false; }
  asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001u), "c"(0));
  if(!(d & (1u << 20))) { return false; }
  msr_write(IA32_EFER, efer | (1ull << 11));
#endif
  return true;
}

// A missing parent needs an entire path down to the leaf. Reserve the path
// before publishing its first entry so a failed insertion leaves no empty tables.
static bool reserve_page_tables(phys_addr_t* frames, unsigned count) {
  for(unsigned i = 0; i < count; ++i) {
    frames[i] = pmm_alloc_pages(1);
    if(!frames[i]) {
      while(i) { pmm_free_pages(frames[--i], 1); }
      return false;
    }
    memset((void*)physical_to_virtual(frames[i]), 0, PAGE_SIZE);
  }
  return true;
}

static bool pmm_map_page_in_root_locked(phys_addr_t root_phys, virt_addr_t vaddr, phys_addr_t paddr,
                                        bool writable, bool user, bool executable, bool replace) {
  if((paddr & (PAGE_SIZE - 1)) != 0 || root_phys == 0) {
    return false;
  }

  pml4_t* pml4 = (pml4_t*)physical_to_virtual(root_phys);

  uint16_t pml4_index = (vaddr >> 39) & 0x1ff;
  page_map_l4_entry_t* pml4_entry = &pml4->entries[pml4_index];

  phys_addr_t tables[3] = {0};
  if(!pml4_entry->present) {
    if(!tables[2] && !reserve_page_tables(tables, 3)) { return false; }
    page_map_l4_entry_t next = {.present = 1, .writable = 1, .user = user,
                             .page_directory_base = tables[2] >> 12};
    __atomic_store(pml4_entry, &next, __ATOMIC_RELEASE);
  }

  page_directory_pointer_t* pdpt = (page_directory_pointer_t*)physical_to_virtual(pml4_entry->page_directory_base << 12);
  uint16_t pdpt_index = (vaddr >> 30) & 0x1ff;
  page_directory_pointer_entry_t* pdpt_entry = &pdpt->entries[pdpt_index];

  if(!pdpt_entry->present) {
    if(!tables[1] && !reserve_page_tables(tables, 2)) { return false; }
    page_directory_pointer_entry_t next = {.present = 1, .writable = 1, .user = user,
                             .page_directory_base = tables[1] >> 12};
    __atomic_store(pdpt_entry, &next, __ATOMIC_RELEASE);
  }

  if(pdpt_entry->large_page) {
    return false;
  }

  page_directory_t* pd = (page_directory_t*)physical_to_virtual(pdpt_entry->page_directory_base << 12);
  uint16_t pd_index = (vaddr >> 21) & 0x1ff;
  page_directory_entry_t* pd_entry = &pd->entries[pd_index];

  if(!pd_entry->present) {
    if(!tables[0] && !reserve_page_tables(tables, 1)) { return false; }
    page_directory_entry_t next = {.present = 1, .writable = 1, .user = user,
                             .page_table_base = tables[0] >> 12};
    __atomic_store(pd_entry, &next, __ATOMIC_RELEASE);
  }

  if(pd_entry->large_page) {
    return false;
  }

  page_table_t* pt = (page_table_t*)physical_to_virtual(pd_entry->page_table_base << 12);
  uint16_t pt_index = (vaddr >> 12) & 0x1ff;
  page_table_entry_t* pt_entry = &pt->entries[pt_index];

  if(pt_entry->present && !replace) return false;
  if(user) {
    pml4_entry->user = 1;
    pdpt_entry->user = 1;
    pd_entry->user = 1;
  }
  bool replacing = pt_entry->present;
  page_table_entry_t leaf = {.present = 1, .writable = writable, .user = user, .no_execute = !executable,
                             .frame = paddr >> 12};
  __atomic_store(pt_entry, &leaf, __ATOMIC_RELEASE);

  if(replacing) { invalidate_mapping(vaddr); }
  else { invlpg((void*)vaddr); }
  return true;
}

bool pmm_map_page_in_root(phys_addr_t root_phys, virt_addr_t vaddr, phys_addr_t paddr, bool writable, bool user) {
  return pmm_map_page_with_permissions(root_phys, vaddr, paddr, writable, user, true);
}

bool pmm_map_page_with_permissions(phys_addr_t root_phys, virt_addr_t vaddr, phys_addr_t paddr,
                                   bool writable, bool user, bool executable) {
  if(!executable && !pmm_enable_nx()) { return false; }
  uint64_t flags = tables_acquire();
  bool result = pmm_map_page_in_root_locked(root_phys, vaddr, paddr, writable, user, executable, true);
  tables_release(flags);
  return result;
}

bool pmm_map_new_kernel_page(phys_addr_t root, virt_addr_t addr, phys_addr_t frame) {
  uint64_t flags = tables_acquire();
  bool result = pmm_map_page_in_root_locked(root, addr, frame, true, false, true, false);
  tables_release(flags);
  return result;
}

bool pmm_map_page(virt_addr_t vaddr, phys_addr_t paddr, bool writable, bool user) {
  return pmm_map_page_in_root(read_cr3(), vaddr, paddr, writable, user);
}

// Private user frames only. Keep the frame resident while PROT_NONE hides it.
void pmm_protect_present_page(phys_addr_t root, virt_addr_t address, bool user, bool write, bool exec) {
  uint64_t flags = tables_acquire();
  pml4_walk_result_t walk = pmm_walk_address(root, address);
  if(walk.pt_entry && walk.pt_entry->present) {
    if(user) {
      walk.pml4_entry->user = 1;
      walk.pdpt_entry->user = 1;
      walk.pd_entry->user = 1;
    }
    page_table_entry_t leaf = *walk.pt_entry;
    leaf.user = user;
    leaf.writable = write;
    leaf.no_execute = !exec;
    __atomic_store(walk.pt_entry, &leaf, __ATOMIC_RELEASE);
    invalidate_mapping(address);
  }
  tables_release(flags);
}

static bool pmm_set_page_executable_locked(phys_addr_t root_phys, virt_addr_t vaddr, bool executable) {
  pml4_walk_result_t walk = pmm_walk_address(root_phys, vaddr);
  if(walk.pt_entry == NULL || !walk.pt_entry->present) {
    return false;
  }
  if(!executable && !pmm_enable_nx()) { return false; }
  walk.pt_entry->no_execute = !executable;
  invalidate_mapping(vaddr);
  return true;
}

bool pmm_set_page_executable(phys_addr_t root_phys, virt_addr_t vaddr, bool executable) {
  uint64_t flags = tables_acquire();
  bool result = pmm_set_page_executable_locked(root_phys, vaddr, executable);
  tables_release(flags);
  return result;
}

pml4_walk_result_t pmm_walk_address(phys_addr_t root_phys, virt_addr_t vaddr) {
  pml4_walk_result_t result = {
    .pml4_entry = NULL,
    .pdpt_entry = NULL,
    .pd_entry = NULL,
    .pt_entry = NULL
  };

  if(root_phys == 0) {
    return result;
  }

  pml4_t* pml4 = (pml4_t*)physical_to_virtual(root_phys);
  uint16_t pml4_index = (vaddr >> 39) & 0x1ff;
  page_map_l4_entry_t* pml4_entry = &pml4->entries[pml4_index];
  result.pml4_entry = pml4_entry;
  if(!pml4_entry->present) {
    return result;
  }

  page_directory_pointer_t* pdpt = (page_directory_pointer_t*)physical_to_virtual(pml4_entry->page_directory_base << 12);
  uint16_t pdpt_index = (vaddr >> 30) & 0x1ff;
  page_directory_pointer_entry_t* pdpt_entry = &pdpt->entries[pdpt_index];
  result.pdpt_entry = pdpt_entry;
  if(!pdpt_entry->present || pdpt_entry->large_page) {
    return result;
  }

  page_directory_t* pd = (page_directory_t*)physical_to_virtual(pdpt_entry->page_directory_base << 12);
  uint16_t pd_index = (vaddr >> 21) & 0x1ff;
  page_directory_entry_t* pd_entry = &pd->entries[pd_index];
  result.pd_entry = pd_entry;
  if(!pd_entry->present || pd_entry->large_page) {
    return result;
  }

  page_table_t* pt = (page_table_t*)physical_to_virtual(pd_entry->page_table_base << 12);
  uint16_t pt_index = (vaddr >> 12) & 0x1ff;
  page_table_entry_t* pt_entry = &pt->entries[pt_index];
  result.pt_entry = pt_entry;

  return result;
}

static bool pt_has_present_entries(const page_table_t* pt) {
  if(pt == NULL) {
    return false;
  }
  for(size_t i = 0; i < 512; i++) {
    if(pt->entries[i].present) {
      return true;
    }
  }
  return false;
}

static bool pd_has_present_entries(const page_directory_t* pd) {
  if(pd == NULL) {
    return false;
  }
  for(size_t i = 0; i < 512; i++) {
    if(pd->entries[i].present) {
      return true;
    }
  }
  return false;
}

static bool pdpt_has_present_entries(const page_directory_pointer_t* pdpt) {
  if(pdpt == NULL) {
    return false;
  }
  for(size_t i = 0; i < 512; i++) {
    if(pdpt->entries[i].present) {
      return true;
    }
  }
  return false;
}

static bool pmm_unmap_page_internal(phys_addr_t root_phys,
                                    virt_addr_t vaddr,
                                    bool free_frame) {
  if(root_phys == 0) {
    return false;
  }

  pml4_walk_result_t walk = pmm_walk_address(root_phys, vaddr);
  if(walk.pt_entry == NULL || !walk.pt_entry->present) {
    return false;
  }

  walk.pt_entry->present = 0;
  phys_addr_t frame = walk.pt_entry->frame << 12;
  walk.pt_entry->frame = 0;
  phys_addr_t detached[3];
  unsigned detached_count = 0;

  if(walk.pd_entry) {
    page_table_t* pt = (page_table_t*)physical_to_virtual(walk.pd_entry->page_table_base << 12);
    if(!pt_has_present_entries(pt)) {
      phys_addr_t pt_phys = walk.pd_entry->page_table_base << 12;
      walk.pd_entry->present = 0;
      walk.pd_entry->page_table_base = 0;
      detached[detached_count++] = pt_phys;
    }
  }

  if(walk.pdpt_entry) {
    page_directory_t* pd = (page_directory_t*)physical_to_virtual(walk.pdpt_entry->page_directory_base << 12);
    if(!pd_has_present_entries(pd)) {
      phys_addr_t pd_phys = walk.pdpt_entry->page_directory_base << 12;
      walk.pdpt_entry->present = 0;
      walk.pdpt_entry->page_directory_base = 0;
      detached[detached_count++] = pd_phys;
    }
  }

  // Process roots copy upper-half PML4 entries and share their PDPTs.
  if(!(vaddr >> 63) && walk.pml4_entry) {
    page_directory_pointer_t* pdpt = (page_directory_pointer_t*)physical_to_virtual(walk.pml4_entry->page_directory_base << 12);
    if(!pdpt_has_present_entries(pdpt)) {
      phys_addr_t pdpt_phys = walk.pml4_entry->page_directory_base << 12;
      walk.pml4_entry->present = 0;
      walk.pml4_entry->page_directory_base = 0;
      detached[detached_count++] = pdpt_phys;
    }
  }

  invalidate_mapping(vaddr);
  for(unsigned i = 0; i < detached_count; ++i) { pmm_free_pages(detached[i], 1); }
  if(free_frame) {
    pmm_free_pages(frame, 1);
  }
  return true;
}

bool pmm_unmap_page_in_root(phys_addr_t root_phys, virt_addr_t vaddr) {
  uint64_t flags = tables_acquire();
  bool removed = pmm_unmap_page_internal(root_phys, vaddr, true);
  tables_release(flags);
  return removed;
}

bool pmm_remove_mapping_in_root(phys_addr_t root_phys, virt_addr_t vaddr) {
  uint64_t flags = tables_acquire();
  bool removed = pmm_unmap_page_internal(root_phys, vaddr, false);
  tables_release(flags);
  return removed;
}

static bool pmm_get_mapping_locked(phys_addr_t root_phys, virt_addr_t vaddr, phys_addr_t* out_phys, bool* out_writable, bool* out_user) {
  if(root_phys == 0) {
    return false;
  }

  pml4_walk_result_t walk = pmm_walk_address(root_phys, vaddr);
  if(walk.pt_entry == NULL || !walk.pt_entry->present) {
    return false;
  }

  if(out_phys) {
    *out_phys = walk.pt_entry->frame << 12;
  }
  if(out_writable) {
    *out_writable = walk.pml4_entry->writable && walk.pdpt_entry->writable &&
                    walk.pd_entry->writable && walk.pt_entry->writable;
  }
  if(out_user) {
    *out_user = walk.pml4_entry->user && walk.pdpt_entry->user && walk.pd_entry->user && walk.pt_entry->user;
  }

  return true;
}

bool pmm_get_mapping(phys_addr_t root_phys, virt_addr_t vaddr, phys_addr_t* out_phys, bool* out_writable, bool* out_user) {
  uint64_t flags = tables_acquire();
  bool result = pmm_get_mapping_locked(root_phys, vaddr, out_phys, out_writable, out_user);
  tables_release(flags);
  return result;
}

static phys_addr_t pmm_clone_kernel_address_space_locked(void) {
  phys_addr_t root_phys = kernel_cr3_phys ? kernel_cr3_phys : read_cr3();
  phys_addr_t new_root = pmm_alloc_pages(1);
  if(new_root == 0) {
    return 0;
  }

  void* src = (void*)physical_to_virtual(root_phys);
  void* dst = (void*)physical_to_virtual(new_root);
  memcpy(dst, src, PAGE_SIZE);

  memset(dst, 0, sizeof(page_map_l4_entry_t) * 256);

  // The copy owns only its top level. Supervisor-only PML4 entries
  // protect all shared kernel descendants without modifying their tables.
  pml4_t* root = dst;
  for(size_t i = 256; i < 512; ++i) { root->entries[i].user = 0; }

  return new_root;
}

phys_addr_t pmm_clone_kernel_address_space(void) {
  uint64_t flags = tables_acquire();
  phys_addr_t result = pmm_clone_kernel_address_space_locked();
  tables_release(flags);
  return result;
}

phys_addr_t pmm_get_kernel_cr3(void) {
  return kernel_cr3_phys;
}

static void set_page_used_locked(uintptr_t physical_address) {
  if(physical_address >= PMM_BITMAP_LIMIT) { return; }
  size_t page_number = physical_address / PAGE_SIZE;
  size_t index = page_number / (sizeof(uint64_t) * 8);
  size_t bit_position = page_number % (sizeof(uint64_t) * 8);
  uint64_t mask = (1UL << bit_position);
  if((page_bitmap[index] & mask) == 0) {
    page_bitmap[index] |= mask;
    if(pmm_free_page_count > 0) {
      pmm_free_page_count--;
    }
  }
}

static uint64_t bitmap_acquire(void) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&bitmap_lock);
  return flags;
}

static void bitmap_release(uint64_t flags) {
  spinlock_unlock(&bitmap_lock);
  interrupts_restore(flags);
}

void set_page_used(phys_addr_t address) {
  uint64_t flags = bitmap_acquire();
  set_page_used_locked(address);
  bitmap_release(flags);
}

static void set_page_row_free(uintptr_t physical_address) {
  size_t page_number = physical_address / PAGE_SIZE;
  size_t index = page_number / (sizeof(unsigned long) * 8);
  uint64_t previous = page_bitmap[index];
  if(previous != PAGE_FREE) {
    pmm_free_page_count += (size_t)__builtin_popcountll(previous);
    page_bitmap[index] = PAGE_FREE;
  }
}

#ifdef MENIOS_ALLOC_PROFILE
static struct {
  uint64_t failures, limited, word_steps, bit_steps;
  alloc_distribution_t pages, alignment, words, bits, ticks, free_ticks;
} bitmap_metrics;
#endif

static phys_addr_t pmm_alloc_internal(size_t page_count,
                                      size_t alignment,
                                      phys_addr_t max_phys_addr) {
  if(page_count == 0) {
    return 0;
  }

  if(alignment < PAGE_SIZE) {
    alignment = PAGE_SIZE;
  }

  size_t alignment_pages = (alignment + PAGE_SIZE - 1) / PAGE_SIZE;
  if(alignment_pages == 0) {
    alignment_pages = 1;
  }

  size_t run_length = 0;
  size_t run_start = 0;

  for(size_t index = 0; index < PAGE_BITMAP_SIZE; index++) {
#ifdef MENIOS_ALLOC_PROFILE
    ++bitmap_metrics.word_steps;
#endif
    uint64_t row = page_bitmap[index];

    if(row == PAGE_BITMAP_FULL) {
      run_length = 0;
      continue;
    }

    for(size_t bit = 0; bit < 64; bit++) {
#ifdef MENIOS_ALLOC_PROFILE
      ++bitmap_metrics.bit_steps;
#endif
      size_t page_number = (index * 64) + bit;

      if((row & (1UL << bit)) == 0) {
        if(run_length == 0) {
          run_start = page_number;
        }

        run_length++;

        if(run_length >= page_count) {
          size_t run_end = page_number + 1; // exclusive
          size_t candidate = run_start;
          if(alignment_pages > 1) {
            size_t aligned = ((run_start + alignment_pages - 1) / alignment_pages) * alignment_pages;
            if(aligned + page_count <= run_end) {
              candidate = aligned;
            } else {
              // alignment pushes beyond current run; keep extended run
              continue;
            }
          }

          phys_addr_t base = (phys_addr_t)candidate * PAGE_SIZE;
          phys_addr_t span = (phys_addr_t)page_count * PAGE_SIZE;
          if(span == 0) {
            return 0;
          }
          if(base > max_phys_addr || (span - 1) > (max_phys_addr - base)) {
            continue;
          }

          for(size_t page = 0; page < page_count; page++) {
            set_page_used_locked(base + (page * PAGE_SIZE));
          }

          return base;
        }
      } else {
        run_length = 0;
      }
    }
  }

  return 0;
}

phys_addr_t pmm_alloc_pages(size_t page_count) {
  return pmm_alloc_aligned_pages(page_count, PAGE_SIZE, UINT64_MAX);
}

phys_addr_t pmm_alloc_aligned_pages(size_t page_count,
                                    size_t alignment,
                                    phys_addr_t max_phys_addr) {
  uint64_t flags = bitmap_acquire();
#ifdef MENIOS_ALLOC_PROFILE
  uint64_t start = alloc_ticks();
  bitmap_metrics.word_steps = bitmap_metrics.bit_steps = 0;
#endif
  phys_addr_t result = pmm_alloc_internal(page_count, alignment, max_phys_addr);
#ifdef MENIOS_ALLOC_PROFILE
  alloc_observe(&bitmap_metrics.ticks, alloc_ticks() - start);
  alloc_observe(&bitmap_metrics.pages, page_count);
  alloc_observe(&bitmap_metrics.alignment, alignment);
  alloc_observe(&bitmap_metrics.words, bitmap_metrics.word_steps);
  alloc_observe(&bitmap_metrics.bits, bitmap_metrics.bit_steps);
  if(!result) alloc_count(&bitmap_metrics.failures);
  if(max_phys_addr != UINT64_MAX) alloc_count(&bitmap_metrics.limited);
#endif
  bitmap_release(flags);
  return result;
}

void pmm_free_pages(phys_addr_t base_address, size_t page_count) {
  if(!page_count || (base_address & (PAGE_SIZE - 1)) || base_address >= PMM_BITMAP_LIMIT ||
     page_count > (PMM_BITMAP_LIMIT - base_address) / PAGE_SIZE) { return; }

  uint64_t flags = bitmap_acquire();
#ifdef MENIOS_ALLOC_PROFILE
  uint64_t start = alloc_ticks();
#endif
  for(size_t page = 0; page < page_count; page++) {
    set_page_free(base_address + (page * PAGE_SIZE));
  }
#ifdef MENIOS_ALLOC_PROFILE
  alloc_observe(&bitmap_metrics.free_ticks, alloc_ticks() - start);
#endif
  bitmap_release(flags);
}

#ifdef MENIOS_ALLOC_PROFILE
void pmm_metrics_snapshot(pmm_metrics_t* out, size_t alignment_pages, phys_addr_t ceiling) {
  uint64_t flags = bitmap_acquire();
  *out = (pmm_metrics_t){
    .failures = bitmap_metrics.failures, .limited_requests = bitmap_metrics.limited,
    .free_pages = pmm_free_page_count, .pages = alloc_summary(&bitmap_metrics.pages),
    .alignment = alloc_summary(&bitmap_metrics.alignment), .words = alloc_summary(&bitmap_metrics.words),
    .bits = alloc_summary(&bitmap_metrics.bits), .ticks = alloc_summary(&bitmap_metrics.ticks),
    .free_ticks = alloc_summary(&bitmap_metrics.free_ticks)
  };
  if(!alignment_pages) alignment_pages = 1;
  size_t run = 0;
  for(size_t word = 0; word < PAGE_BITMAP_SIZE; ++word) {
    if(page_bitmap[word] == PAGE_BITMAP_FULL) { run = 0; continue; }
    for(size_t bit = 0; bit < 64; ++bit) {
      size_t page = word * 64 + bit;
      if((page + 1) * PAGE_SIZE - 1 > ceiling) goto finished;
      if(page_bitmap[word] & (1ull << bit)) run = 0;
      else if(run || page % alignment_pages == 0) ++run;
      if(run > out->largest_run) out->largest_run = run;
    }
  }
finished:
  bitmap_release(flags);
}
#endif

uint8_t get_page_status(uintptr_t physical_address) {
  if(physical_address >= PMM_BITMAP_LIMIT) { return PAGE_USED; }
  serial_printf("get_page_status: %d\n", __LINE__);
  size_t page_number = physical_address / PAGE_SIZE;
  size_t index = page_number / (sizeof(uint64_t) * 8);
  size_t bit_position = page_number % (sizeof(uint64_t) * 8);
  
  serial_printf("get_page_status: %d - idx %d - pa %lx\n", __LINE__, index, physical_address);
  uint64_t flags = bitmap_acquire();
  uint8_t result = (page_bitmap[index] & (1UL << bit_position)) ? PAGE_USED : PAGE_FREE;
  bitmap_release(flags);
  return result;
}

void bulk_page_bitmap_as_free(uint64_t base, uint64_t size) {
  if(base >= PMM_BITMAP_LIMIT) { return; }
  if(size > PMM_BITMAP_LIMIT - base) { size = PMM_BITMAP_LIMIT - base; }
  if(size == 0) {
    return;
  }

  if(base % PAGE_SIZE == 0 && size % PAGE_SIZE == 0) {
    pmm_total_usable_pages += (size_t)(size / PAGE_SIZE);
    for(uint64_t p = base; p < base + size; p += PAGE_SIZE) {
      uint64_t b = p - base;
      uint64_t r = size - b;

      if(p % PAGE_ROW_SIZE == 0 && r > PAGE_ROW_SIZE) {
        set_page_row_free(p);
        p += (PAGE_ROW_SIZE - PAGE_SIZE);
      }

      set_page_free(p);
    }
  } else {
    serial_printf("bulk_page_bitmap_as_free what?\n");
  }
}

void list_memory_areas() {
  uint64_t mem_total = 0;
  uint64_t mem_available = 0;
  uint64_t mem_framebuffer = 0;

  struct limine_memmap_response* memmap_response;

  if(memmap_request.response == NULL) {
    printf("== error reading limine_memmap_response ==\n");
    serial_error("== error reading limine_memmap_response ==\n");
    halt();
  }

  memmap_response = memmap_request.response;
  
  for(uint64_t e = 0; e < memmap_response->entry_count; e++) {
    logk("  %2lu: base: %016lx - size: %10lu - type: %s\n", e, memmap_response->entries[e]->base, 
      memmap_response->entries[e]->length,
      mem_type[memmap_response->entries[e]->type]);

    serial_printf("  Entry %lu:  base: %lx - size: %lu (%lx) - type: %s\n", e, memmap_response->entries[e]->base, 
      memmap_response->entries[e]->length, 
      memmap_response->entries[e]->length, 
      mem_type[memmap_response->entries[e]->type]);

    switch(memmap_response->entries[e]->type) {
    case LIMINE_MEMMAP_USABLE:
      mem_available += memmap_response->entries[e]->length;
      bulk_page_bitmap_as_free(memmap_response->entries[e]->base, memmap_response->entries[e]->length);
      break;
    case LIMINE_MEMMAP_FRAMEBUFFER:
      mem_framebuffer += memmap_response->entries[e]->length;
      break;
    }

    mem_total += memmap_response->entries[e]->length;
  }

  serial_printf("  Total: %luMB - available: %luMB - video: %luMB\n", 
    mem_total / (1024 * 1024), 
    mem_available / (1024 * 1024), 
    mem_framebuffer / (1024 * 1024));

  logk("  Total: %luMB - available: %luMB - video: %luMB\n", 
    mem_total / (1024 * 1024), 
    mem_available / (1024 * 1024), 
    mem_framebuffer / (1024 * 1024));

}

void pmm_get_stats(pmm_stats_t* stats) {
  if(stats == NULL) {
    return;
  }
  uint64_t flags = bitmap_acquire();
  stats->usable_pages = pmm_total_usable_pages;
  stats->free_pages = pmm_free_page_count;
  bitmap_release(flags);
}

void pmm_kernel_offset_initialize(void) {
  logk("Getting kernel offset.\n");
  serial_printf("> pmm_kernel_offset_initialize\n");
  kernel_offset = hhdm_request.response->offset;
  serial_printf("  Kernel offset %lx:\n", kernel_offset);
}

void pmm_set_kernel_offset(virt_addr_t offset) {
  kernel_offset = offset;
}

virt_addr_t get_kernel_offset() {
  return kernel_offset;
}

void pmm_page_bitmap_initialize(void) {
  logk("Initing page bitmap.\n");
  memsetl(&page_bitmap, PAGE_BITMAP_FULL, PAGE_BITMAP_SIZE);
  pmm_free_page_count = 0;
}

uint64_t get_first_free_page() {
  uint64_t flags = bitmap_acquire();

  for(size_t p = 0; p < PAGE_BITMAP_SIZE; p++) {
    uint64_t page_row = page_bitmap[p];
    if(page_row != PAGE_BITMAP_FULL) {
      for(int b = 0; b < 64; b++) {
        if((page_row & (1UL << b)) == 0) {
          bitmap_release(flags);
          serial_printf("get_first_free_page: first free page: %d - %lx - %lx - %lx\n", b, 
            p * PAGE_ROW_SIZE, 
            page_row, 
            (p * PAGE_ROW_SIZE) + (b * PAGE_SIZE));

          return (p * PAGE_ROW_SIZE) + (b * PAGE_SIZE);
        }
      }
    }
  }

  bitmap_release(flags);
  serial_printf("get_first_free_page: no free page found\n");

  return 0L;
}

phys_addr_t read_cr3() {
#ifdef __x86_64__
  phys_addr_t value;
  asm volatile("movq %%cr3, %0" : "=r" (value));
  return value;
#else
  return 0;
#endif
}

void pmm_cr3_initialize(void) {
  kernel_cr3_phys = read_cr3();
  clear_kernel_user_permissions(kernel_cr3_phys);
  logk("CR3 is @ %p\n", active_root());
}

void write_cr3(phys_addr_t value) {
#ifdef __x86_64__
  asm volatile("mov %0, %%cr3" :: "r"(value) : "memory");
#endif

}

#ifndef MENIOS_KERNEL
void pmm_set_pagetable_root(virt_addr_t root_vaddr) { test_root = root_vaddr; }
#endif

void pml4_map(uintptr_t vaddr, pml4_map_t* map) {
  map->pml4 = (vaddr >> 39) & 0x1ff;
  map->pdpt = (vaddr >> 30) & 0x1ff;
  map->pd = (vaddr >> 21) & 0x1ff;
  map->pt = (vaddr >> 12) & 0x1ff;
  map->offset = vaddr & 0xfff;
}

uintptr_t get_first_free_virtual_address(uintptr_t offset) {
  serial_printf("get_first_free_virtual_address: offset: %lx\n", offset);
  pml4_t* root = (pml4_t*)active_root();

  pml4_map_t map;

  pml4_map(offset, &map);

  serial_printf("get_first_free_virtual_address: pml4e %lx - pdpte %lx - pde %lx - pte %lx - offset %lx\n",
    map.pml4,
    map.pdpt,
    map.pd,
    map.pt,
    map.offset);

  for(uint64_t pml4_e = (offset >> 39) & 0x1ff; pml4_e < 0x200; pml4_e++) {
    if(!root->entries[pml4_e].present) {
      uintptr_t base = pml4_e << 39;
      serial_printf("found: pml4e %lx\n", base);
      return base | VADDR_UNUSED;
    }

    page_directory_pointer_t* pdpt = 
      (page_directory_pointer_t*)physical_to_virtual(root->entries[pml4_e].page_directory_base << 12);

    for(uint64_t pdpt_e = (offset >> 30) & 0x1ff; pdpt_e < 0x200; pdpt_e++) {
      if(!pdpt->entries[pdpt_e].present) {
        uintptr_t base = (pml4_e << 39) | (pdpt_e << 30);
        serial_printf("get_first_free_virtual_address: found: pdpte: %lx(%lx) | %lx(%lx) - %lx\n", pml4_e, pml4_e << 39, pdpt_e, pdpt_e << 30, base);
        return base | VADDR_UNUSED;
      }

      page_directory_t* pd = 
        (page_directory_t*)physical_to_virtual(pdpt->entries[pdpt_e].page_directory_base << 12);

      for(uint64_t pd_e = (offset >> 21) & 0x1ff; pd_e < 0x200; pd_e++) {
        if(!pd->entries[pd_e].present) {
          uintptr_t base = (pml4_e << 39) | (pdpt_e << 30) | (pd_e << 21);
          serial_printf("get_first_free_virtual_address: found: pde: %lx(%lx) | %lx(%lx) | %lx(%lx) - %lx\n", 
            pml4_e, 
            pml4_e << 39, 
            pdpt_e, 
            pdpt_e << 30, 
            pd_e, 
            pd_e << 21, 
            base);

          return base | VADDR_UNUSED;
        }

        page_table_t* pt = (page_table_t*)physical_to_virtual(pd->entries[pd_e].page_table_base << 12);

        for(uint64_t pt_e = (offset >> 12) & 0x1ff; pt_e < 0x200; pt_e++) {
          if(!pt->entries[pt_e].present) {
            uintptr_t base = (pml4_e << 39) | (pdpt_e << 30) | (pd_e << 21) | (pt_e << 12);
            serial_printf("      found: pte: %lx(%lx) | %lx(%lx) | %lx(%lx) | %lx(%lx) - %lx\n", 
              pml4_e, 
              pml4_e << 39, 
              pdpt_e, 
              pdpt_e << 30, 
              pd_e, 
              pd_e << 21, 
              pt_e, 
              pt_e << 12, 
              base);

            return base | VADDR_UNUSED;
          }
        }
      }
    }
  }
  serial_printf("get_first_free_virtual_address: WWWWWWHHHHHHHYYYYYYY?");
  return 0L;
}

/*
- define the handler for page fault
- set the bitmap with all pages as PAGE_USED
- map the available memory using data from Limine
- set the free memory addresses as free pages in the bitmap
- load the used pages and set as PAGE_USED in bitmap
- test a page fault:
  - get the equivalent page in bitmap and mark as PAGE_USED
  - set the equivalent page in CR3 as writable
  - set any value in the request address
  - read the value in the request address
*/
void pmm_initialize(void) {
  logk("Initing Physical memory manager\n");
  serial_puts("\n- Initing Physical memory manager:\n");

  pmm_page_bitmap_initialize();

  list_memory_areas();
  
  pmm_kernel_offset_initialize();

  pmm_cr3_initialize();
}
