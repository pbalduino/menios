#include <unity.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <kernel/vm.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/mman.h>
#include "../src/kernel/user/elf_loader.c"

#define HD_PAGES 2025
#define MAX_FRAMES (4 * HD_PAGES)
#define MAX_MAPS 64
#define BASE (VM_MMAP_BASE + PAGE_SIZE)
static proc_info_t parent, child;
proc_info_p current;
static unsigned char frames[MAX_FRAMES][PAGE_SIZE];
static bool used[MAX_FRAMES];
static struct mapping { phys_addr_t root, phys; virt_addr_t addr; bool write, user, exec; } maps[MAX_MAPS];
static unsigned heap_allocations, frame_allocations, frame_frees;
static bool fail_alloc, fail_heap;
static unsigned fail_frame_at;
static virt_addr_t fail_map_at;
static bool expect_private_device_copy;

void* kmalloc(size_t size) { void* p = fail_heap ? NULL : malloc(size); if(p) { heap_allocations++; } return p; }
void kfree(void* p) { if(p) { heap_allocations--; } free(p); }
phys_addr_t pmm_alloc_pages(size_t count) {
  if(!count || fail_alloc || (fail_frame_at && frame_allocations == fail_frame_at)) { return 0; }
  size_t run = 0;
  for(size_t i = 0; i < MAX_FRAMES; i++) {
    run = used[i] ? 0 : run + 1;
    if(run == count) {
      size_t first = i + 1 - count;
      for(size_t j = first; j <= i; ++j) {
        used[j] = true;
        memset(frames[j], 0xaa, PAGE_SIZE);
      }
      frame_allocations += count;
      return (first + 1) * PAGE_SIZE;
    }
  }
  return 0;
}
void pmm_free_pages(phys_addr_t phys, size_t count) {
  TEST_ASSERT_EQUAL_size_t(1, count);
  size_t i = phys / PAGE_SIZE - 1;
  TEST_ASSERT_TRUE(i < MAX_FRAMES && used[i]);
  used[i] = false; frame_frees++;
}
virt_addr_t physical_to_virtual(phys_addr_t phys) {
  size_t i = phys / PAGE_SIZE - 1;
  TEST_ASSERT_TRUE(i < MAX_FRAMES && used[i]);
  return (virt_addr_t)frames[i];
}
static struct mapping* find(phys_addr_t root, virt_addr_t addr) {
  addr &= ~((virt_addr_t)PAGE_SIZE - 1);
  for(size_t i = 0; i < MAX_MAPS; i++) {
    if(maps[i].root == root && maps[i].addr == addr) { return &maps[i]; }
  }
  return NULL;
}
bool pmm_get_mapping(phys_addr_t root, virt_addr_t addr, phys_addr_t* out, bool* write, bool* user) {
  struct mapping* m = find(root, addr);
  if(!m) { return false; }
  if(out) { *out = m->phys; }
  if(write) { *write = m->write; }
  if(user) { *user = m->user; }
  return true;
}
bool pmm_map_page_in_root(phys_addr_t root, virt_addr_t addr, phys_addr_t phys, bool write, bool user) {
  if(addr == fail_map_at) { return false; }
  TEST_ASSERT_NULL(find(root, addr));
  for(size_t i = 0; i < MAX_MAPS; i++) {
    if(!maps[i].root) {
      maps[i] = (struct mapping){root, phys, addr, write, user, true};
      return true;
    }
  }
  return false;
}

bool pmm_map_page_with_permissions(phys_addr_t root, virt_addr_t address, phys_addr_t frame,
                                   bool writable, bool user, bool exec) {
  return pmm_map_page_in_root(root, address, frame, writable, user) && pmm_set_page_executable(root, address, exec);
}
bool pmm_set_page_executable(phys_addr_t root, virt_addr_t addr, bool exec) {
  struct mapping* m = find(root, addr); if(!m) { return false; } m->exec = exec; return true;
}
bool pmm_unmap_page_in_root(phys_addr_t root, virt_addr_t addr) {
  struct mapping* m = find(root, addr); if(!m) { return false; }
  pmm_free_pages(m->phys, 1); memset(m, 0, sizeof(*m)); return true;
}
bool pmm_remove_mapping_in_root(phys_addr_t root, virt_addr_t addr) {
  struct mapping* m = find(root, addr);
  if(!m) { return false; }
  memset(m, 0, sizeof(*m));
  return true;
}

bool proc_register_user_segment(proc_info_p proc, phys_addr_t phys, size_t count) {
  (void)proc; (void)phys; (void)count;
  if(expect_private_device_copy && proc == &child && count == 1) { return true; }
  TEST_FAIL_MESSAGE("Lazy mappings must not depend on the legacy segment registry"); return false;
}
void proc_unregister_user_segment(proc_info_p proc, phys_addr_t phys, size_t count) {
  (void)proc; (void)phys; (void)count;
}
file_t* proc_file_get(proc_info_p proc, int fd, uint32_t* flags) {
  (void)proc; (void)fd; (void)flags; return NULL;
}
int file_unref(file_t* file) { (void)file; return 0; }

void setUp(void) {
  memset(&parent, 0, sizeof(parent)); memset(&child, 0, sizeof(child));
  memset(maps, 0, sizeof(maps)); memset(used, 0, sizeof(used));
  parent.address_space_root = 0x100000; child.address_space_root = 0x200000;
  parent.user_mode = true; parent.mmap_base = 0x40000000; parent.mmap_limit = 0x80000000;
  fail_map_at = 0; expect_private_device_copy = false;
  current = &parent; fail_alloc = fail_heap = false; fail_frame_at = 0; heap_allocations = frame_allocations = frame_frees = 0;
}
static void clear(proc_info_p p) {
  while(p->vm_region_count) {
    vm_region_t r = p->vm_regions[p->vm_region_count - 1];
    TEST_ASSERT_TRUE(vm_unmap(p, r.base, r.length));
  }
}
void tearDown(void) {
  clear(&parent); clear(&child);
  TEST_ASSERT_EQUAL_UINT(frame_allocations, frame_frees);
  TEST_ASSERT_EQUAL_UINT(0, heap_allocations);
}
static uint8_t* touch(proc_info_p proc, virt_addr_t addr) {
  TEST_ASSERT_TRUE(vm_region_handle_fault(proc, addr, false, true, true, false));
  struct mapping* m = find(proc->address_space_root, addr);
  TEST_ASSERT_NOT_NULL(m);
  return (uint8_t*)physical_to_virtual(m->phys);
}

void test_reserve_sparse_clone_and_free_committed_pages_only(void) {
  vm_map_params_t params = {BASE, 64 * PAGE_SIZE,
    VM_REGION_FLAG_USER | VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE | VM_REGION_FLAG_GUARDED, VM_REGION_MMAP};
  TEST_ASSERT_TRUE(vm_map(&parent, &params));
  TEST_ASSERT_EQUAL_UINT(0, frame_allocations);
  uint8_t* p = touch(&parent, BASE + 3 * PAGE_SIZE); p[0] = 42;
  touch(&parent, BASE + PAGE_SIZE);
  TEST_ASSERT_EQUAL_UINT(2, frame_allocations);
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  TEST_ASSERT_EQUAL_UINT(4, frame_allocations);
  struct mapping* m = find(child.address_space_root, BASE + 3 * PAGE_SIZE);
  uint8_t* c = (uint8_t*)physical_to_virtual(m->phys);
  TEST_ASSERT_EQUAL_UINT8(42, c[0]); c[0] = 7; TEST_ASSERT_EQUAL_UINT8(42, p[0]);
  TEST_ASSERT_FALSE(vm_region_handle_fault(&child, BASE - 1, false, true, true, false));
  TEST_ASSERT_TRUE(vm_range_overlaps(&child, BASE - PAGE_SIZE, PAGE_SIZE));
  clear(&parent);
  uint8_t* hole = touch(&child, BASE + 2 * PAGE_SIZE);
  TEST_ASSERT_EACH_EQUAL_UINT8(0, hole, PAGE_SIZE);
}

void test_snapshot_survives_parent_unmap_and_clones_untouched_pages(void) {
  vm_map_params_t params = {BASE, 2 * PAGE_SIZE,
    VM_REGION_FLAG_USER | VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE, VM_REGION_DATA};
  TEST_ASSERT_TRUE(vm_map(&parent, &params));
  vm_backing_t* backing = vm_backing_create("initial", 7);
  TEST_ASSERT_TRUE(vm_region_set_backing(&parent.vm_regions[0], backing, BASE + PAGE_SIZE, 0, 7));
  vm_backing_unref(backing);
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  TEST_ASSERT_EQUAL_UINT(0, frame_allocations);
  clear(&parent);
  TEST_ASSERT_EQUAL_UINT(1, heap_allocations);
  uint8_t* data = touch(&child, BASE + PAGE_SIZE);
  TEST_ASSERT_EQUAL_MEMORY("initial", data, 7);
  TEST_ASSERT_EACH_EQUAL_UINT8(0, data + 7, PAGE_SIZE - 7);
}

void test_mmap_guards_hints_overflow_and_reuse(void) {
  void* first = kmmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  TEST_ASSERT_NOT_EQUAL(MAP_FAILED, first);
  TEST_ASSERT_EQUAL_UINT(0, frame_allocations);
  TEST_ASSERT_EQUAL_PTR(MAP_FAILED, kmmap((char*)first - PAGE_SIZE, PAGE_SIZE,
                                         PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0));
  TEST_ASSERT_EQUAL_PTR(MAP_FAILED, kmmap(NULL, SIZE_MAX, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0));
  TEST_ASSERT_EQUAL_PTR(MAP_FAILED, kmmap(NULL, 0, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0));
  TEST_ASSERT_EQUAL_INT(0, kmunmap(first, PAGE_SIZE));
  TEST_ASSERT_EQUAL_PTR(first, kmmap(NULL, PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0));
  TEST_ASSERT_FALSE(vm_region_handle_fault(&parent, (virt_addr_t)first, false, true, true, false));
}

void test_clone_allocation_failure_releases_child_backing_reference(void) {
  vm_map_params_t params = {BASE, PAGE_SIZE,
    VM_REGION_FLAG_USER | VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE, VM_REGION_DATA};
  TEST_ASSERT_TRUE(vm_map(&parent, &params));
  vm_backing_t* backing = vm_backing_create("data", 4);
  TEST_ASSERT_TRUE(vm_region_set_backing(&parent.vm_regions[0], backing, BASE, 0, 4));
  vm_backing_unref(backing);
  touch(&parent, BASE);
  fail_alloc = true;
  TEST_ASSERT_FALSE(vm_clone(&child, &parent));
  clear(&child);
  TEST_ASSERT_EQUAL_UINT(1, heap_allocations);
  TEST_ASSERT_NOT_NULL(find(parent.address_space_root, BASE));
}

static int snapshot_stat(file_t* file, struct stat* st) {
  (void)file; memset(st, 0, sizeof(*st)); st->st_mode = S_IFREG | 0600; st->st_size = 6; return 0;
}
static int64_t snapshot_read(file_t* file, void* buffer, size_t length, size_t offset) {
  (void)file;
  if(offset >= 6) { return 0; }
  if(length > 2) { length = 2; } // Exercise short reads while constructing the snapshot.
  if(length > 6 - offset) { length = 6 - offset; }
  memcpy(buffer, "abcdef" + offset, length); return length;
}
void test_file_snapshot_short_reads_bounds_and_permissions(void) {
  const file_ops_t ops = {.stat=snapshot_stat, .read_at=snapshot_read};
  file_t file = {.ops=&ops, .mode=FILE_MODE_READ};
  size_t bytes; int error;
  vm_backing_t* backing = vm_backing_from_file(&file, 0, PAGE_SIZE, &bytes, &error);
  TEST_ASSERT_NOT_NULL(backing); TEST_ASSERT_EQUAL_size_t(6, bytes); TEST_ASSERT_EQUAL_INT(0, error);
  vm_map_params_t params = {BASE, PAGE_SIZE,
    VM_REGION_FLAG_USER | VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE, VM_REGION_MMAP};
  TEST_ASSERT_TRUE(vm_map(&parent, &params));
  TEST_ASSERT_TRUE(vm_region_set_backing(&parent.vm_regions[0], backing, BASE, 0, bytes));
  vm_backing_unref(backing);
  TEST_ASSERT_EQUAL_MEMORY("abcdef", touch(&parent, BASE), 6);
  TEST_ASSERT_NULL(vm_backing_from_file(&file, 6, PAGE_SIZE, &bytes, &error));
  TEST_ASSERT_NULL(vm_backing_from_file(&file, 0, 2 * PAGE_SIZE, &bytes, &error));
  file.mode = FILE_MODE_WRITE;
  TEST_ASSERT_NULL(vm_backing_from_file(&file, 0, PAGE_SIZE, &bytes, &error));
  TEST_ASSERT_EQUAL_INT(EACCES, error);
}

static uint8_t image[512];
static Elf64_Ehdr* make_image(void) {
  memset(image, 0, sizeof(image));
  Elf64_Ehdr* hdr = (Elf64_Ehdr*)image;
  memcpy(hdr->e_ident, "\177ELF\2\1", 6);
  hdr->e_type = ET_EXEC; hdr->e_machine = EM_X86_64; hdr->e_version = EV_CURRENT;
  hdr->e_phoff = sizeof(*hdr); hdr->e_phentsize = sizeof(Elf64_Phdr); hdr->e_phnum = 1;
  hdr->e_entry = VM_TEXT_BASE + 17;
  Elf64_Phdr* ph = (Elf64_Phdr*)(image + hdr->e_phoff);
  *ph = (Elf64_Phdr){.p_type=PT_LOAD, .p_flags=PF_R|PF_X, .p_offset=256,
                    .p_vaddr=VM_TEXT_BASE+17, .p_filesz=3, .p_memsz=2*PAGE_SIZE};
  memcpy(image+256, "elf", 3); return hdr;
}
void test_elf_reserves_and_retains_image_without_allocating_frames(void) {
  make_image(); uint64_t entry = 0;
  TEST_ASSERT_TRUE(elf64_load_image(&parent, parent.address_space_root, image, sizeof(image), &entry));
  TEST_ASSERT_EQUAL_UINT64(VM_TEXT_BASE+17, entry);
  TEST_ASSERT_EQUAL_UINT(0, frame_allocations);
  memset(image, 0, sizeof(image));
  TEST_ASSERT_TRUE(vm_region_handle_fault(&parent, VM_TEXT_BASE+17, false, false, true, true));
  struct mapping* m = find(parent.address_space_root, VM_TEXT_BASE);
  uint8_t* p = (uint8_t*)physical_to_virtual(m->phys);
  TEST_ASSERT_EQUAL_MEMORY("elf", p+17, 3);
  TEST_ASSERT_EACH_EQUAL_UINT8(0, p+20, PAGE_SIZE-20);
  TEST_ASSERT_FALSE(m->write); TEST_ASSERT_TRUE(m->exec);
}
void test_invalid_elf_rolls_back_reserved_regions_and_backing(void) {
  Elf64_Ehdr* hdr = make_image(); hdr->e_entry = VM_TEXT_BASE + 99 * PAGE_SIZE;
  TEST_ASSERT_FALSE(elf64_load_image(&parent, parent.address_space_root, image, sizeof(image), NULL));
  TEST_ASSERT_EQUAL_size_t(0, parent.vm_region_count); TEST_ASSERT_EQUAL_UINT(0, heap_allocations);
  hdr = make_image(); hdr->e_phoff = UINT64_MAX - 10;
  TEST_ASSERT_FALSE(elf64_load_image(&parent, parent.address_space_root, image, sizeof(image), NULL));
}

static void test_image_windows_and_guard_boundaries(void) {
  Elf64_Ehdr* hdr = make_image();
  Elf64_Phdr* ph = (Elf64_Phdr*)(image + hdr->e_phoff);
  hdr->e_phnum = 2;
  ph[1] = (Elf64_Phdr){.p_type=PT_LOAD, .p_flags=PF_R|PF_W,
                         .p_vaddr=VM_DATA_BASE, .p_memsz=PAGE_SIZE};
  TEST_ASSERT_TRUE(elf64_load_image(&parent, parent.address_space_root, image, sizeof(image), NULL));
  clear(&parent);
  const virt_addr_t invalid[] = {VM_DATA_BASE - PAGE_SIZE, VM_RODATA_BASE, VM_IMAGE_LIMIT,
                                 VM_STACK_TOP - PAGE_SIZE, VM_MMAP_BASE, UINT64_MAX - PAGE_SIZE};
  for(size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
    ph[1].p_vaddr = invalid[i];
    TEST_ASSERT_FALSE(elf64_load_image(&parent, parent.address_space_root, image, sizeof(image), NULL));
    TEST_ASSERT_EQUAL_size_t(0, parent.vm_region_count);
  }
  vm_map_params_t map = {VM_MMAP_BASE, PAGE_SIZE, VM_REGION_FLAG_USER, VM_REGION_MMAP};
  TEST_ASSERT_FALSE(vm_map(&parent, &map));
  map.base = VM_MMAP_LIMIT - PAGE_SIZE;
  TEST_ASSERT_FALSE(vm_map(&parent, &map));
  map.base -= PAGE_SIZE;
  TEST_ASSERT_TRUE(vm_map(&parent, &map));
  TEST_ASSERT_TRUE(vm_region_is_guard(vm_region_find(&parent, VM_MMAP_LIMIT-1), VM_MMAP_LIMIT-1));
}

static void test_detaching_shared_mapping_preserves_other_attachment(void) {
  uintptr_t addr = 0x41100000;
  phys_addr_t frame = pmm_alloc_pages(1);
  proc_info_p tasks[] = {&parent, &child};
  for(unsigned i = 0; i < 2; ++i) {
    TEST_ASSERT_TRUE(vm_region_add(tasks[i], addr, PAGE_SIZE, VM_REGION_SHARED, VM_REGION_FLAG_USER));
    TEST_ASSERT_TRUE(pmm_map_page_in_root(tasks[i]->address_space_root, addr, frame, true, true));
  }
  TEST_ASSERT_TRUE(vm_unmap(&child, addr, PAGE_SIZE));
  TEST_ASSERT_NOT_NULL(find(parent.address_space_root, addr));
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
  TEST_ASSERT_TRUE(vm_unmap(&parent, addr, PAGE_SIZE));
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
  pmm_free_pages(frame, 1);
}

static void fragment_memory(void) {
  for(size_t i = 1; i < MAX_FRAMES; i += 2) { used[i] = true; }
  TEST_ASSERT_EQUAL_UINT64(0, pmm_alloc_pages(2));
}

static void test_fragmented_views_rollback_fork_and_permissions(void) {
  fragment_memory();
  vm_backing_t* owner = NULL;
  TEST_ASSERT_EQUAL_INT(0, vm_backing_resize_pages(&owner, 3 * PAGE_SIZE));
  uint32_t ro = VM_REGION_FLAG_USER | VM_REGION_FLAG_READ;
  size_t length = 3 * PAGE_SIZE;
  virt_addr_t suffix = BASE + length;
  fail_map_at = BASE + PAGE_SIZE;
  TEST_ASSERT_FALSE(vm_map_backing_pages(&parent, BASE, length, ro, owner, 0));
  TEST_ASSERT_NULL(find(parent.address_space_root, BASE));
  TEST_ASSERT_EQUAL_UINT(0, parent.vm_region_count);
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
  fail_map_at = 0;
  TEST_ASSERT_FALSE(vm_map_backing_pages(&parent, BASE, length, ro, owner, PAGE_SIZE));
  TEST_ASSERT_FALSE(vm_map_backing_pages(&parent, BASE, length, ro, owner, SIZE_MAX - PAGE_SIZE + 1));
  TEST_ASSERT_FALSE(vm_map_backing_pages(&parent, BASE, PAGE_SIZE, ro, owner, 1));
  TEST_ASSERT_FALSE(vm_map_backing_pages(&parent, BASE, length, ro | VM_REGION_FLAG_EXEC, owner, 0));
  TEST_ASSERT_TRUE(vm_map_backing_pages(&parent, BASE, length, ro | VM_REGION_FLAG_WRITE, owner, 0));
  TEST_ASSERT_TRUE(vm_map_backing_pages(&parent, suffix, 2 * PAGE_SIZE, ro, owner, PAGE_SIZE));
  TEST_ASSERT_EQUAL_INT(-EBUSY, vm_backing_resize_pages(&owner, 1));
  vm_backing_unref(owner);
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  for(unsigned i = 0; i < 3; ++i) {
    phys_addr_t frame = (1 + 2 * i) * PAGE_SIZE;
    TEST_ASSERT_EQUAL_UINT64(frame, find(parent.address_space_root, BASE + i * PAGE_SIZE)->phys);
    struct mapping* full = find(child.address_space_root, BASE + i * PAGE_SIZE);
    TEST_ASSERT_NOT_NULL(full);
    TEST_ASSERT_EQUAL_UINT64(frame, full->phys);
    TEST_ASSERT_TRUE(full->write);
    TEST_ASSERT_FALSE(full->exec);
    if(i) {
      struct mapping* sub = find(child.address_space_root, suffix + (i - 1) * PAGE_SIZE);
      TEST_ASSERT_NOT_NULL(sub);
      TEST_ASSERT_EQUAL_UINT64(frame, sub->phys);
      TEST_ASSERT_FALSE(sub->exec);
      TEST_ASSERT_FALSE(sub->write);
    }
  }
  TEST_ASSERT_FALSE(vm_unmap(&parent, suffix, PAGE_SIZE));
  clear(&parent);
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
  clear(&child);
  TEST_ASSERT_EQUAL_UINT(3, frame_frees);
}

static void test_transactional_vector_resize_and_zero_padding(void) {
  vm_backing_t* owner = NULL;
  size_t original = PAGE_SIZE + 37;
  TEST_ASSERT_EQUAL_INT(0, vm_backing_resize_pages(&owner, original));
  uint8_t* first = (void*)physical_to_virtual(vm_backing_page(owner, 0));
  uint8_t* last = (void*)physical_to_virtual(vm_backing_page(owner, 1));
  for(size_t i = 0; i < PAGE_SIZE; ++i) {
    TEST_ASSERT_EQUAL_UINT8(0, last[i]);
    first[i] = 11;
    last[i] = 22;
  }
  vm_backing_t* saved = owner;
  fail_heap = true;
  TEST_ASSERT_EQUAL_INT(-ENOMEM, vm_backing_resize_pages(&owner, 9 * PAGE_SIZE));
  fail_heap = false;
  fail_frame_at = frame_allocations + 3;
  TEST_ASSERT_EQUAL_INT(-ENOMEM, vm_backing_resize_pages(&owner, 9 * PAGE_SIZE));
  TEST_ASSERT_EQUAL_PTR(saved, owner);
  TEST_ASSERT_EQUAL_UINT(3, frame_frees);
  TEST_ASSERT_EQUAL_UINT64(0, vm_backing_page(owner, 2));
  TEST_ASSERT_EQUAL_UINT8(22, last[37]);
  fail_frame_at = 0;
  TEST_ASSERT_EQUAL_INT(-EFBIG, vm_backing_resize_pages(&owner, SIZE_MAX));
  TEST_ASSERT_EQUAL_INT(0, vm_backing_resize_pages(&owner, 3 * PAGE_SIZE));
  TEST_ASSERT_EQUAL_UINT8(11, first[PAGE_SIZE - 1]);
  TEST_ASSERT_EQUAL_UINT8(22, last[36]);
  TEST_ASSERT_EQUAL_UINT8(0, last[37]);
  TEST_ASSERT_EQUAL_INT(0, vm_backing_resize_pages(&owner, 13));
  TEST_ASSERT_EQUAL_UINT8(11, first[12]);
  TEST_ASSERT_EQUAL_UINT8(0, first[13]);
  TEST_ASSERT_EQUAL_INT(0, vm_backing_resize_pages(&owner, 0));
  TEST_ASSERT_NULL(owner);
}

static void test_fragmented_full_hd_double_buffers(void) {
  fragment_memory();
  vm_backing_t* displayed = NULL;
  for(unsigned i = 0; i < 4; ++i) {
    vm_backing_t* next = NULL;
    TEST_ASSERT_EQUAL_INT(0, vm_backing_resize_pages(&next, HD_PAGES * PAGE_SIZE));
    TEST_ASSERT_EQUAL_UINT(i ? 2 * HD_PAGES : HD_PAGES, frame_allocations - frame_frees);
    vm_backing_unref(displayed);
    displayed = next;
  }
  vm_backing_unref(displayed);
  printf("SHM fragmented free frames before=%u peak-used=%u after=%u\n",
         MAX_FRAMES / 2, 2 * HD_PAGES, MAX_FRAMES / 2 - frame_allocations + frame_frees);
}

static void test_device_mapping_lifetime(void) {
  phys_addr_t device = pmm_alloc_pages(1);
  vm_backing_t* owner = vm_backing_take_pages(device, 1);
  TEST_ASSERT_NOT_NULL(owner);
  TEST_ASSERT_TRUE(vm_map_physical(&parent, BASE, device, PAGE_SIZE, VM_REGION_FLAG_USER | VM_REGION_FLAG_READ, owner));
  vm_backing_unref(owner); // Mode switch releases the driver's own reference.
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
  expect_private_device_copy = true;
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  struct mapping* copy = find(child.address_space_root, BASE);
  TEST_ASSERT_NOT_NULL(copy);
  TEST_ASSERT_TRUE(copy->phys != device);
  TEST_ASSERT_EQUAL_MEMORY(frames[device / PAGE_SIZE - 1], frames[copy->phys / PAGE_SIZE - 1], PAGE_SIZE);
  TEST_ASSERT_EQUAL_INT(0, kmunmap((void*)BASE, PAGE_SIZE));
  TEST_ASSERT_EQUAL_UINT(1, frame_frees);
  clear(&child);
  TEST_ASSERT_EQUAL_UINT(2, frame_frees);
}

static void test_device_rollback_and_exit_only_detach_unowned_frames(void) {
  const phys_addr_t device = 0x200000;
  fail_map_at = BASE + PAGE_SIZE;
  TEST_ASSERT_FALSE(vm_map_physical(&parent, BASE, device, 2*PAGE_SIZE, VM_REGION_FLAG_USER, NULL));
  TEST_ASSERT_NULL(find(parent.address_space_root, BASE));
  TEST_ASSERT_EQUAL_UINT(0, parent.vm_region_count);
  TEST_ASSERT_TRUE(vm_map_physical(&parent, BASE, device, PAGE_SIZE, VM_REGION_FLAG_USER, NULL));
  clear(&parent);
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_fragmented_views_rollback_fork_and_permissions);
  RUN_TEST(test_transactional_vector_resize_and_zero_padding);
  RUN_TEST(test_fragmented_full_hd_double_buffers);
  RUN_TEST(test_device_mapping_lifetime);
  RUN_TEST(test_device_rollback_and_exit_only_detach_unowned_frames);
  RUN_TEST(test_reserve_sparse_clone_and_free_committed_pages_only);
  RUN_TEST(test_detaching_shared_mapping_preserves_other_attachment);
  RUN_TEST(test_snapshot_survives_parent_unmap_and_clones_untouched_pages);
  RUN_TEST(test_mmap_guards_hints_overflow_and_reuse);
  RUN_TEST(test_elf_reserves_and_retains_image_without_allocating_frames);
  RUN_TEST(test_image_windows_and_guard_boundaries);
  RUN_TEST(test_invalid_elf_rolls_back_reserved_regions_and_backing);
  RUN_TEST(test_clone_allocation_failure_releases_child_backing_reference);
  RUN_TEST(test_file_snapshot_short_reads_bounds_and_permissions);
  return UNITY_END();
}
