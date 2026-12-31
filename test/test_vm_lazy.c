#include <unity.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>
#include <string.h>
#include <kernel/vm.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/mman.h>
#include <sys/mount.h>
#include "../src/kernel/user/elf_loader.c"

#define HD_PAGES 2025
#define MAX_FRAMES (4 * HD_PAGES)
#define MAX_MAPS 544
#define BASE (VM_MMAP_BASE + PAGE_SIZE)
static proc_info_t parent, child;
proc_info_p current;
static unsigned char frames[MAX_FRAMES][PAGE_SIZE];
static bool used[MAX_FRAMES];
static struct mapping { phys_addr_t root, phys; virt_addr_t addr; bool write, user, exec; } maps[MAX_MAPS];
static unsigned heap_allocations, frame_allocations, frame_frees;
static bool fail_alloc, fail_heap;
static size_t metadata_ceiling, comparisons;
void vm_count_region_comparison(void) { ++comparisons; }
static unsigned fail_frame_at;
static virt_addr_t fail_map_at;
static bool expect_private_device_copy;

void* kmalloc(size_t size) { void* p = (fail_heap || (metadata_ceiling && heap_allocations >= metadata_ceiling)) ? NULL : malloc(size); if(p) { heap_allocations++; } return p; }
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
static file_t* test_descriptor;
int vfs_fstat(file_t* file, struct stat* st) { return file->ops->stat(file, st); }

file_t* proc_file_get(proc_info_p proc, int fd, uint32_t* flags) {
  (void)proc; (void)flags; return fd == 7 ? test_descriptor : NULL;
}
int file_unref(file_t* file) { (void)file; return 0; }

bool pmm_enable_nx(void) { return true; }
void smp_user_quiesce(proc_info_p owner) { TEST_ASSERT_EQUAL_PTR(&parent, owner); }
void pmm_protect_present_page(phys_addr_t root, virt_addr_t addr, bool user, bool write, bool exec) {
  struct mapping* m = find(root, addr);
  if(m) { m->user = user; m->write = write; m->exec = exec; }
}

void setUp(void) {
  memset(&parent, 0, sizeof(parent)); memset(&child, 0, sizeof(child));
  memset(maps, 0, sizeof(maps)); memset(used, 0, sizeof(used));
  parent.address_space_root = 0x100000; child.address_space_root = 0x200000;
  parent.user_mode = true; parent.mmap_base = 0x40000000; parent.mmap_limit = 0x80000000;
  fail_map_at = 0; expect_private_device_copy = false;
  metadata_ceiling = 0;
  test_descriptor = NULL;
  current = &parent; fail_alloc = fail_heap = false; fail_frame_at = 0; heap_allocations = frame_allocations = frame_frees = 0;
}
static void clear(proc_info_p p) {
  while(vm_region_first(p)) {
    vm_region_t* r = vm_region_first(p);
    TEST_ASSERT_TRUE(vm_unmap(p, r->base, r->length));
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
  TEST_ASSERT_TRUE(vm_region_set_backing(vm_region_first(&parent), backing, BASE + PAGE_SIZE, 0, 7));
  vm_backing_unref(backing);
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  TEST_ASSERT_EQUAL_UINT(0, frame_allocations);
  clear(&parent);
  TEST_ASSERT_EQUAL_UINT(2, heap_allocations); // One region and one shared snapshot.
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
  TEST_ASSERT_TRUE(vm_region_set_backing(vm_region_first(&parent), backing, BASE, 0, 4));
  vm_backing_unref(backing);
  touch(&parent, BASE);
  fail_alloc = true;
  TEST_ASSERT_FALSE(vm_clone(&child, &parent));
  clear(&child);
  TEST_ASSERT_EQUAL_UINT(2, heap_allocations); // One region and one shared snapshot.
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
  TEST_ASSERT_TRUE(vm_region_set_backing(vm_region_first(&parent), backing, BASE, 0, bytes));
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
  TEST_ASSERT_EQUAL_size_t(0, parent.regions.tree.count); TEST_ASSERT_EQUAL_UINT(0, heap_allocations);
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
    TEST_ASSERT_EQUAL_size_t(0, parent.regions.tree.count);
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
  TEST_ASSERT_EQUAL_UINT(0, parent.regions.tree.count);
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
  TEST_ASSERT_EQUAL_UINT(0, parent.regions.tree.count);
  TEST_ASSERT_TRUE(vm_map_physical(&parent, BASE, device, PAGE_SIZE, VM_REGION_FLAG_USER, NULL));
  clear(&parent);
  TEST_ASSERT_EQUAL_UINT(0, frame_frees);
}

static void test_region_pressure_and_transactional_clone(void) {
  parent.regions.limit = 8;
  void* ranges[8];
  for(unsigned i = 0; i < 8; ++i) {
    ranges[i] = kmmap(NULL, PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT_NOT_EQUAL(MAP_FAILED, ranges[i]);
  }
  TEST_ASSERT_EQUAL_PTR(MAP_FAILED, kmmap(NULL, PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  TEST_ASSERT_EQUAL_INT(ENOMEM, parent.err_no);
  size_t live = heap_allocations;
  for(unsigned extra = 0; extra < 8; ++extra) {
    metadata_ceiling = live + extra;
    TEST_ASSERT_FALSE(vm_clone(&child, &parent));
    TEST_ASSERT_EQUAL_size_t(0, child.regions.tree.count);
    TEST_ASSERT_EQUAL_size_t(live, heap_allocations);
  }
  metadata_ceiling = 0;
  fail_heap = true;
  TEST_ASSERT_EQUAL_INT(0, kmunmap(ranges[3], PAGE_SIZE));
  TEST_ASSERT_EQUAL_PTR(MAP_FAILED, kmmap(NULL, PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  TEST_ASSERT_EQUAL_size_t(7, parent.regions.tree.count);
  fail_heap = false;
  TEST_ASSERT_NOT_EQUAL(MAP_FAILED, kmmap(ranges[3], PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  TEST_ASSERT_EQUAL_size_t(8, parent.regions.high_water);
}

static void test_loader_unwinds_only_its_own_reservations(void) {
  // Insert between two out-of-order LOADs before the loader starts.
  vm_region_t* keep = vm_region_add(&parent, VM_RODATA_BASE, PAGE_SIZE, VM_REGION_RODATA, 0);
  TEST_ASSERT_NOT_NULL(keep);
  Elf64_Ehdr* hdr = make_image();
  hdr->e_phnum = 3;
  Elf64_Phdr* ph = (Elf64_Phdr*)(image + hdr->e_phoff);
  ph[1] = ph[0];
  ph[0] = (Elf64_Phdr){.p_type=PT_LOAD, .p_flags=PF_R|PF_W, .p_vaddr=VM_DATA_BASE, .p_memsz=PAGE_SIZE};
  ph[2] = (Elf64_Phdr){.p_type=PT_LOAD, .p_flags=PF_R, .p_vaddr=VM_RODATA_BASE, .p_memsz=PAGE_SIZE};
  for(unsigned allowed = 0; allowed <= 3; ++allowed) {
    metadata_ceiling = 1 + allowed;
    TEST_ASSERT_FALSE(elf64_load_image(&parent, parent.address_space_root, image, sizeof(image), NULL));
    TEST_ASSERT_EQUAL_PTR(keep, vm_region_find(&parent, VM_RODATA_BASE));
    TEST_ASSERT_EQUAL_size_t(1, parent.regions.tree.count);
    TEST_ASSERT_EQUAL_UINT(1, heap_allocations);
  }
}

static void test_shared_and_guarded_requests_wrap_into_one_remaining_hole(void) {
  parent.mmap_base = BASE;
  parent.mmap_limit = BASE + 9 * PAGE_SIZE;
  parent.mmap_next = BASE + 8 * PAGE_SIZE;
  TEST_ASSERT_NOT_NULL(vm_region_add(&parent, BASE, PAGE_SIZE, VM_REGION_MMAP, 0));
  TEST_ASSERT_NOT_NULL(vm_region_add(&parent, BASE + 4 * PAGE_SIZE, 5 * PAGE_SIZE, VM_REGION_MMAP, 0));
  virt_addr_t out;
  TEST_ASSERT_EQUAL_INT(0, vm_region_place(&parent, 0, 3*PAGE_SIZE, 0, &out));
  TEST_ASSERT_EQUAL_UINT64(BASE + PAGE_SIZE, out);
  TEST_ASSERT_EQUAL_PTR((void*)(BASE+2*PAGE_SIZE), kmmap(NULL, PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  TEST_ASSERT_EQUAL_INT(-ENOMEM, vm_region_place(&parent, 0, PAGE_SIZE, 0, &out));
}

static unsigned region_random(unsigned* state) {
  *state ^= *state << 13;
  *state ^= *state >> 17;
  *state ^= *state << 5;
  return *state;
}

static void test_random_reservations_against_page_oracle(void) {
  enum { BUCKETS = 32, ARENA = BUCKETS * 8 };
  vm_region_t* pages[ARENA] = {0};
  vm_region_t* slots[BUCKETS] = {0};
  unsigned state = 0x12345678;
  parent.mmap_base = BASE;
  parent.mmap_limit = BASE + ARENA * PAGE_SIZE;
  for(unsigned step = 0; step < 3000; ++step) {
    unsigned slot = region_random(&state) % BUCKETS;
    unsigned page = slot * 8 + 1;
    unsigned guard = region_random(&state) % 2;
    unsigned len = 1 + region_random(&state) % 5;
    if(slots[slot]) {
      vm_region_remove(&parent, slots[slot]);
      slots[slot] = NULL;
      memset(&pages[slot * 8], 0, 8 * sizeof(pages[0]));
    } else {
      slots[slot] = vm_region_add(&parent, BASE + page * PAGE_SIZE, len * PAGE_SIZE,
                                  VM_REGION_MMAP, guard ? VM_REGION_FLAG_GUARDED : 0);
      TEST_ASSERT_NOT_NULL(slots[slot]);
      for(unsigned i = page-guard; i < page+len+guard; ++i) { pages[i] = slots[slot]; }
    }
    unsigned cursor = region_random(&state) % ARENA;
    TEST_ASSERT_EQUAL_PTR(pages[cursor], vm_region_find(&parent, BASE + (cursor+1)*PAGE_SIZE - 1));
    parent.mmap_next = BASE + cursor * PAGE_SIZE;
    virt_addr_t expected = 0, got = 0;
    unsigned first = cursor >= guard ? cursor - guard : 0;
    for(unsigned j = 0; j < ARENA; ++j) {
      unsigned i = (j+first) % ARENA;
      unsigned span = len + 2*guard;
      if(i + span > ARENA) { continue; }
      unsigned k = 0;
      while(k < span && !pages[i+k]) { ++k; }
      if(k == span) { expected = BASE + (i+guard)*PAGE_SIZE; break; }
    }
    int rc = vm_region_place(&parent, 0, len * PAGE_SIZE, guard * PAGE_SIZE, &got);
    TEST_ASSERT_EQUAL_INT(expected ? 0 : -ENOMEM, rc);
    TEST_ASSERT_EQUAL_UINT64(expected, got);
  }
}

static unsigned long long now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static void test_ordered_map_scale_and_gap_oracle(void) {
  const unsigned sizes[] = {32,128,512,1024};
  vm_region_t* refs[1024];
  for(unsigned k = 0; k < 4; ++k) {
    unsigned n = sizes[k];
    unsigned long long start = now_ns();
    for(unsigned j = 0; j < n; ++j) {
      unsigned i = (j * 701 + 29) % n;
      refs[i] = vm_region_add(&parent, BASE + 4 * i * PAGE_SIZE, PAGE_SIZE,
                              VM_REGION_MMAP, VM_REGION_FLAG_GUARDED);
      TEST_ASSERT_NOT_NULL(refs[i]);
    }
    unsigned long long inserted = now_ns();
    comparisons = 0;
    for(unsigned j = 0; j < n; ++j) {
      unsigned i = (j * 109 + 17) % n;
      virt_addr_t start = BASE + 4 * i * PAGE_SIZE;
      for(unsigned page = 0; page < 4; ++page) {
        virt_addr_t address = start - PAGE_SIZE + page * PAGE_SIZE;
        TEST_ASSERT_EQUAL_PTR(page == 3 ? NULL : refs[i], vm_region_find(&parent, address));
      }
    }
    size_t lookups = comparisons;
    unsigned long long found = now_ns();
    parent.mmap_limit = BASE - PAGE_SIZE + 4 * n * PAGE_SIZE;
    parent.mmap_next = parent.mmap_limit - PAGE_SIZE;
    for(unsigned j = 0; j < n; j += 2) {
      vm_region_remove(&parent, refs[j]);
      refs[j] = NULL;
    }
    comparisons = 0;
    for(unsigned j = 0; j < n; ++j) {
      unsigned i = (j * 109 + 17) % n;
      parent.mmap_next = BASE + i * 4 * PAGE_SIZE;
      virt_addr_t out;
      TEST_ASSERT_EQUAL_INT(0, vm_region_place(&parent, 0, PAGE_SIZE, PAGE_SIZE, &out));
      // Odd slots are occupied. After the last one, placement wraps.
      virt_addr_t expected = parent.mmap_next;
      if(i % 2) {
        expected = i+1 == n ? BASE : BASE + (4*i+3)*PAGE_SIZE;
      }
      TEST_ASSERT_EQUAL_UINT64(expected, out);
    }
    size_t placements = comparisons;
    clear(&parent);
    unsigned long long end = now_ns();
    printf("VM_MAP n=%u descriptor=%zu lookup-comparisons=%zu/%u placement-comparisons=%zu/%u insert-us=%llu lookup-us=%llu retire-and-place-us=%llu\n",
           n, sizeof(vm_region_t), lookups, 4*n, placements, n,
           (inserted-start)/1000, (found-inserted)/1000, (end-found)/1000);
    TEST_ASSERT_TRUE(lookups <= 4*n*21);
    TEST_ASSERT_EQUAL_UINT(0, heap_allocations);
  }
}

static int executable_stat(file_t* file, struct stat* st) {
  snapshot_stat(file, st);
  st->st_mode |= 0100;
  return 0;
}
static void test_dynamic_header_validation(void) {
  Elf64_Ehdr* h = make_image();
  h->e_ident[6] = EV_CURRENT; h->e_ehsize = sizeof(*h);
  h->e_entry = 32; h->e_type = ET_DYN; h->e_phnum = 2;
  Elf64_Phdr* ph = (void*)(image + h->e_phoff);
  ph[0] = (Elf64_Phdr){.p_type=PT_LOAD, .p_flags=PF_R|PF_X, .p_filesz=sizeof(image),
                        .p_memsz=PAGE_SIZE, .p_align=PAGE_SIZE};
  ph[1] = (Elf64_Phdr){.p_type=PT_INTERP, .p_offset=256, .p_filesz=sizeof(MENIOS_INTERP)};
  memcpy(image + 256, MENIOS_INTERP, sizeof(MENIOS_INTERP));
  elf_plan_t plan;
  TEST_ASSERT_TRUE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  TEST_ASSERT_TRUE(plan.interp);
  TEST_ASSERT_EQUAL_UINT(h->e_phoff, plan.phdr);
  ph[1].p_filesz--;
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  ph[1].p_filesz++;
  h->e_phnum = 3; ph[2] = ph[1];
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  ph[2] = ph[0];
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  h->e_phnum = 2; ph[0].p_align = 5;
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  ph[0].p_align = PAGE_SIZE; h->e_entry = PAGE_SIZE;
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  h->e_entry = 32; ph[0].p_memsz = UINT64_MAX;
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, sizeof(image), PAGE_SIZE, true, &plan));
  TEST_ASSERT_FALSE(elf_dynamic_plan(image, 24, PAGE_SIZE, true, &plan));
}

static void test_image_descriptor_permissions(void) {
  file_ops_t ops = {.stat = snapshot_stat, .read_at = snapshot_read};
  file_t file = {.ops = &ops, .mode = FILE_MODE_READ};
  test_descriptor = &file;
  menios_image_segment_t s = {.memory_size=PAGE_SIZE, .file_size=3, .prot=PROT_READ | PROT_EXEC};
  TEST_ASSERT_EQUAL_INT(-EACCES, kmap_file_image(7, 0, PAGE_SIZE, PAGE_SIZE, &s, 1));
  ops.stat = executable_stat;
  file.mount_flags = MS_NOEXEC;
  TEST_ASSERT_EQUAL_INT(-EACCES, kmap_file_image(7, 0, PAGE_SIZE, PAGE_SIZE, &s, 1));
  file.mount_flags = 0;
  long base = kmap_file_image(7, 0, PAGE_SIZE, PAGE_SIZE, &s, 1);
  TEST_ASSERT_TRUE(base > 0);
  TEST_ASSERT_EQUAL_INT(-EACCES, kmprotect((void*)base, PAGE_SIZE, PROT_READ | PROT_WRITE));
}
static void test_resident_image_pressure(void) {
  static const uint8_t bytes[520 * PAGE_SIZE];
  menios_image_segment_t segment={.memory_size=sizeof(bytes), .file_size=sizeof(bytes), .prot=PROT_READ|PROT_EXEC};
  child.mmap_base=parent.mmap_base;
  child.mmap_limit=parent.mmap_limit;
  vm_backing_t* backing=vm_backing_create(bytes,sizeof(bytes));
  vm_backing_identify_image(backing,1,2);
  long base=vm_image_map(&parent,0,sizeof(bytes),PAGE_SIZE,&segment,1,backing,false);
  TEST_ASSERT_TRUE(base>0);
  for(size_t i=0;i<520;++i) {
    TEST_ASSERT_TRUE(vm_region_handle_fault(&parent,base+i*PAGE_SIZE,false,false,true,true));
  }
  vm_backing_unref(backing);
  backing=vm_backing_create(bytes,sizeof(bytes));
  vm_backing_identify_image(backing,1,2);
  long other=vm_image_map(&child,0,sizeof(bytes),PAGE_SIZE,&segment,1,backing,false);
  vm_backing_unref(backing);
  TEST_ASSERT_TRUE(other>0);
  fail_map_at=other;
  TEST_ASSERT_FALSE(vm_region_handle_fault(&child,other,false,false,true,true));
  fail_map_at=0;
  TEST_ASSERT_TRUE(vm_region_handle_fault(&child,other,false,false,true,true));
  TEST_ASSERT_EQUAL_UINT64(find(parent.address_space_root,base)->phys,find(child.address_space_root,other)->phys);
  struct vm_image_stats stats;
  vm_image_stats_read(&stats);
  TEST_ASSERT_EQUAL_UINT(512,stats.frames);
  TEST_ASSERT_EQUAL_UINT(513,stats.mappings);
  TEST_ASSERT_EQUAL_UINT(8,stats.private_pages);
  vm_unmap_all(&parent);
  TEST_ASSERT_FALSE(find(child.address_space_root,other)->write);
  vm_unmap_all(&child);
  vm_image_stats_read(&stats);
  TEST_ASSERT_EQUAL_UINT(0,stats.frames+stats.mappings+stats.private_pages);
}

static void test_reserved_images(void) {
  unsigned char bytes[PAGE_SIZE + 8] = {0};
  bytes[PAGE_SIZE + 3] = 73;
  bytes[PAGE_SIZE + 4] = 99;
  vm_backing_t* backing = vm_backing_create(bytes, sizeof(bytes));
  menios_image_segment_t parts[] = {
    {.offset = 0, .memory_size = PAGE_SIZE, .file_size = 1, .prot = PROT_READ | PROT_EXEC},
    {.offset = 2*PAGE_SIZE + 3, .memory_size = PAGE_SIZE, .file_offset = PAGE_SIZE + 3,
     .file_size = 1, .prot = PROT_READ | PROT_WRITE}
  };
  size_t span = 4 * PAGE_SIZE, align = 8 * PAGE_SIZE;
  long base = vm_image_map(&parent, 0, span, align, parts, 2, backing, false);
  TEST_ASSERT_TRUE(base > 0 && base % align == 0);
  TEST_ASSERT_EQUAL_INT(-EEXIST, vm_image_map(&parent, base, span, align, parts, 2, backing, false));
  TEST_ASSERT_EQUAL_INT(-EINVAL, vm_image_map(&parent, 0, span, 3*PAGE_SIZE, parts, 2, backing, false));
  TEST_ASSERT_EQUAL_INT(-EINVAL, kmunmap((void*)base, PAGE_SIZE));
  TEST_ASSERT_EQUAL_INT(-EACCES, kmprotect((void*)(base + PAGE_SIZE), PAGE_SIZE, PROT_READ));
  TEST_ASSERT_EQUAL_INT(-EACCES, kmprotect((void*)base, PAGE_SIZE, PROT_READ | PROT_WRITE));
  TEST_ASSERT_FALSE(vm_region_handle_fault(&parent, base + PAGE_SIZE, false, false, true, false));
  TEST_ASSERT_TRUE(vm_region_handle_fault(&parent, base, false, false, true, true));
  uint8_t* data = touch(&parent, base + 2*PAGE_SIZE);
  TEST_ASSERT_EQUAL_UINT(0, data[2]);
  TEST_ASSERT_EQUAL_UINT(73, data[3]);
  TEST_ASSERT_EQUAL_UINT(0, data[4]);
  TEST_ASSERT_EQUAL_INT(0, kmprotect((void*)(base + 2*PAGE_SIZE), PAGE_SIZE, PROT_READ));
  long second = vm_image_map(&parent, 0, span, align, parts, 2, backing, false);
  TEST_ASSERT_TRUE(second > base);
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  TEST_ASSERT_EQUAL_INT(0, kmunmap((void*)base, span));
  parts[1].offset = 3;
  TEST_ASSERT_EQUAL_INT(-EINVAL, vm_image_map(&parent, base, span, align, parts, 2, backing, false));
  TEST_ASSERT_NULL(vm_region_find(&parent, base - PAGE_SIZE));
  parts[1].offset = 2*PAGE_SIZE + 3;
  parent.regions.limit = parent.regions.tree.count + 2;
  TEST_ASSERT_EQUAL_INT(-ENOMEM, vm_image_map(&parent, base, span, align, parts, 2, backing, false));
  TEST_ASSERT_NULL(vm_region_find(&parent, base - PAGE_SIZE));
  parent.regions.limit = 0;
  TEST_ASSERT_EQUAL_INT(base, vm_image_map(&parent, base, span, align, parts, 2, backing, false));
  TEST_ASSERT_EQUAL_INT(0, vm_image_release(&child, base, span));
  vm_backing_unref(backing);
}

static void test_partial_protect(void) {
  int rw = PROT_READ | PROT_WRITE;
  char* p = kmmap(NULL, 4 * PAGE_SIZE, rw, MAP_ANON | MAP_PRIVATE, -1, 0);
  TEST_ASSERT_NOT_EQUAL(MAP_FAILED, p);
  virt_addr_t base = (virt_addr_t)p;
  touch(&parent, base + PAGE_SIZE)[0] = 37;
  vm_region_t* region = vm_region_find(&parent, base);
  TEST_ASSERT_EQUAL_INT(-EINVAL, kmprotect(p + 1, PAGE_SIZE, PROT_NONE));
  TEST_ASSERT_EQUAL_INT(-EINVAL, kmprotect(p, SIZE_MAX, PROT_NONE));
  TEST_ASSERT_EQUAL_INT(-EINVAL, kmprotect(p, PAGE_SIZE, 8));
  TEST_ASSERT_EQUAL_INT(-ENOMEM, kmprotect(p - PAGE_SIZE, PAGE_SIZE, PROT_NONE));
  TEST_ASSERT_EQUAL_INT(-ENOMEM, kmprotect(p, 5 * PAGE_SIZE, PROT_NONE));
  TEST_ASSERT_EQUAL_INT(-EACCES, kmprotect(p, PAGE_SIZE, rw | PROT_EXEC));
  fail_heap = true;
  TEST_ASSERT_EQUAL_INT(-ENOMEM, kmprotect(p + PAGE_SIZE, 2 * PAGE_SIZE, PROT_NONE));
  TEST_ASSERT_TRUE(find(parent.address_space_root, base + PAGE_SIZE)->write);
  fail_heap = false;
  TEST_ASSERT_EQUAL_INT(0, kmprotect(p + PAGE_SIZE, 2 * PAGE_SIZE, PROT_NONE));
  TEST_ASSERT_EQUAL_UINT(2, region->run_count);
  TEST_ASSERT_FALSE(find(parent.address_space_root, base + PAGE_SIZE)->user);
  TEST_ASSERT_FALSE(vm_region_handle_fault(&parent, base + 2*PAGE_SIZE, false, false, true, false));
  TEST_ASSERT_TRUE(vm_clone(&child, &parent));
  TEST_ASSERT_FALSE(find(child.address_space_root, base + PAGE_SIZE)->user);
  TEST_ASSERT_EQUAL_INT(0, kmprotect(p + PAGE_SIZE, PAGE_SIZE, PROT_READ));
  struct mapping* page = find(parent.address_space_root, base + PAGE_SIZE);
  TEST_ASSERT_TRUE(page->user);
  TEST_ASSERT_FALSE(page->write);
  TEST_ASSERT_EQUAL_UINT(37, *(uint8_t*)physical_to_virtual(page->phys));
  TEST_ASSERT_EQUAL_INT(0, kmprotect(p + PAGE_SIZE, 2 * PAGE_SIZE, rw));
  TEST_ASSERT_EQUAL_UINT(0, region->run_count);
  TEST_ASSERT_FALSE(find(child.address_space_root, base + PAGE_SIZE)->user);
  TEST_ASSERT_EQUAL_UINT(0, vm_region_access(vm_region_first(&child), base + PAGE_SIZE));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_resident_image_pressure);
  RUN_TEST(test_dynamic_header_validation);
  RUN_TEST(test_image_descriptor_permissions);
  RUN_TEST(test_reserved_images);
  RUN_TEST(test_partial_protect);
  RUN_TEST(test_region_pressure_and_transactional_clone);
  RUN_TEST(test_loader_unwinds_only_its_own_reservations);
  RUN_TEST(test_shared_and_guarded_requests_wrap_into_one_remaining_hole);
  RUN_TEST(test_ordered_map_scale_and_gap_oracle);
  RUN_TEST(test_random_reservations_against_page_oracle);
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
