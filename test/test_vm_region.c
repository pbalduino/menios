#include <unity.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/vm_region.h>
#include <string.h>
#include <stdlib.h>

static proc_info_t process;
static unsigned char page[PAGE_SIZE];
static const phys_addr_t frame = 0x8000;
static const virt_addr_t base = 0x10000;
static virt_addr_t mapped_address;
static bool mapped;
static bool allocation_succeeds;
static bool mapping_succeeds;
static bool registration_succeeds;
static unsigned free_count;
static unsigned unmap_count;
static unsigned registration_count;
static unsigned backing_allocations;
static bool expected_writable;
static bool expected_zero;
static bool executable;

// Alternating occupied extents leave only descriptor-sized holes.
static vm_region_t extents[256];
static bool occupied[256], fragmented_heap;

void* kmalloc(size_t length) {
  void* p = NULL;
  if(fragmented_heap) {
    if(length > sizeof(extents[0])) { return NULL; }
    for(unsigned i = 0; i < 256; ++i) {
      if(!occupied[i]) { occupied[i] = true; p = &extents[i]; break; }
    }
  } else {
    p = malloc(length);
  }
  if(p) { backing_allocations++; }
  return p;
}
void kfree(void* p) {
  if(p) { backing_allocations--; }
  if(fragmented_heap && p) {
    size_t i = (vm_region_t*)p - extents;
    TEST_ASSERT_TRUE(i < 256 && occupied[i] && !(i % 2));
    occupied[i] = false;
  } else { free(p); }
}
bool pmm_get_mapping(phys_addr_t root, virt_addr_t address, phys_addr_t* out, bool* w, bool* u) {
  (void)root; (void)w; (void)u;
  if(!mapped || address != mapped_address) { return false; }
  if(out) { *out = frame; }
  return true;
}
bool pmm_set_page_executable(phys_addr_t root, virt_addr_t address, bool value) {
  (void)root; (void)address;
  executable = value;
  return true;
}

phys_addr_t pmm_alloc_pages(size_t count) {
  TEST_ASSERT_EQUAL_size_t(1, count);
  return allocation_succeeds ? frame : 0;
}

virt_addr_t physical_to_virtual(phys_addr_t address) {
  TEST_ASSERT_EQUAL_UINT64(frame, address);
  return (virt_addr_t)page;
}

void pmm_free_pages(phys_addr_t address, size_t count) {
  TEST_ASSERT_EQUAL_UINT64(frame, address);
  TEST_ASSERT_EQUAL_size_t(1, count);
  TEST_ASSERT_FALSE_MESSAGE(mapped, "A mapped frame must not return to the allocator");
  free_count++;
}

bool pmm_map_page_in_root(phys_addr_t root, virt_addr_t address, phys_addr_t physical,
                          bool writable, bool user) {
  TEST_ASSERT_EQUAL_UINT64(process.address_space_root, root);
  TEST_ASSERT_EQUAL_UINT64(frame, physical);
  TEST_ASSERT_EQUAL_UINT64(base + PAGE_SIZE, address);
  TEST_ASSERT_EQUAL(expected_writable, writable);
  TEST_ASSERT_TRUE(user);
  if(expected_zero) { TEST_ASSERT_EACH_EQUAL_UINT8(0, page, sizeof(page)); }
  mapped_address = address;
  mapped = mapping_succeeds;
  return mapping_succeeds;
}

bool pmm_map_page_with_permissions(phys_addr_t root, virt_addr_t address, phys_addr_t frame,
                                   bool writable, bool user, bool exec) {
  return pmm_map_page_in_root(root, address, frame, writable, user) && pmm_set_page_executable(root, address, exec);
}

bool pmm_remove_mapping_in_root(phys_addr_t root, virt_addr_t address) {
  TEST_ASSERT_EQUAL_UINT64(process.address_space_root, root);
  TEST_ASSERT_EQUAL_UINT64(mapped_address, address);
  TEST_ASSERT_TRUE(mapped);
  mapped = false;
  unmap_count++;
  return true;
}

bool pmm_unmap_page_in_root(phys_addr_t root, virt_addr_t address) {
  if(!pmm_remove_mapping_in_root(root,address)) { return false; }
  // Match PMM's contract: unmapping releases the backing frame too.
  pmm_free_pages(frame, 1);
  return true;
}

bool proc_register_user_segment(proc_info_p proc, phys_addr_t physical, size_t count) {
  TEST_ASSERT_EQUAL_PTR(&process, proc);
  TEST_ASSERT_EQUAL_UINT64(frame, physical);
  TEST_ASSERT_EQUAL_size_t(1, count);
  TEST_ASSERT_TRUE(mapped);
  registration_count++;
  return registration_succeeds;
}

void setUp(void) {
  memset(&process, 0, sizeof(process));
  memset(page, 0xa5, sizeof(page));
  process.address_space_root = 0x4000;
  mapped_address = 0;
  mapped = false;
  allocation_succeeds = true;
  mapping_succeeds = true;
  registration_succeeds = true;
  free_count = 0;
  unmap_count = 0;
  registration_count = 0;
  expected_writable = true;
  expected_zero = true;
  executable = false;
  backing_allocations = 0;
}

void tearDown(void) {
  while(vm_region_first(&process)) { vm_region_remove(&process, vm_region_first(&process)); }
  TEST_ASSERT_EQUAL_UINT(0, backing_allocations);
}

static void check_growth(uint32_t direction) {
  bool down = direction == VM_REGION_FLAG_GROW_DOWN;
  TEST_ASSERT_TRUE(vm_region_add(&process, base, 2 * PAGE_SIZE,
                                down ? VM_REGION_STACK : VM_REGION_HEAP,
                                direction | VM_REGION_FLAG_WRITE | VM_REGION_FLAG_USER));
  vm_region_t* region = vm_region_first(&process);
  virt_addr_t initial_base = region->committed_base;
  virt_addr_t initial_top = region->committed_top;
  bool success = allocation_succeeds && mapping_succeeds && registration_succeeds;

  // Use an unaligned fault to check that rollback targets the mapped page.
  TEST_ASSERT_EQUAL(success, vm_region_handle_page_fault(&process, base + PAGE_SIZE + 37,
                                                       false, true, true));
  TEST_ASSERT_EQUAL(success, mapped);
  TEST_ASSERT_EQUAL_UINT(allocation_succeeds && !success ? 1 : 0, free_count);
  TEST_ASSERT_EQUAL_UINT(allocation_succeeds && mapping_succeeds && !registration_succeeds ? 1 : 0,
                         unmap_count);
  TEST_ASSERT_EQUAL_UINT(allocation_succeeds && mapping_succeeds ? 1 : 0, registration_count);
  TEST_ASSERT_EQUAL_UINT64(success ? base + PAGE_SIZE : initial_base, region->committed_base);
  TEST_ASSERT_EQUAL_UINT64(success ? base + 2 * PAGE_SIZE : initial_top, region->committed_top);
}

void test_grow_down_registration_failure_releases_once(void) {
  registration_succeeds = false;
  check_growth(VM_REGION_FLAG_GROW_DOWN);
}

void test_grow_up_registration_failure_releases_once(void) {
  registration_succeeds = false;
  check_growth(VM_REGION_FLAG_GROW_UP);
}

void test_grow_down_mapping_failure_releases_frame(void) {
  mapping_succeeds = false;
  check_growth(VM_REGION_FLAG_GROW_DOWN);
}

void test_grow_up_mapping_failure_releases_frame(void) {
  mapping_succeeds = false;
  check_growth(VM_REGION_FLAG_GROW_UP);
}

void test_grow_down_allocation_failure_preserves_region(void) {
  allocation_succeeds = false;
  check_growth(VM_REGION_FLAG_GROW_DOWN);
}

void test_grow_up_allocation_failure_preserves_region(void) {
  allocation_succeeds = false;
  check_growth(VM_REGION_FLAG_GROW_UP);
}

void test_grow_down_success_keeps_mapping(void) {
  check_growth(VM_REGION_FLAG_GROW_DOWN);
}

void test_grow_up_success_keeps_mapping(void) {
  check_growth(VM_REGION_FLAG_GROW_UP);
}

static vm_region_t* lazy_region(vm_region_type_t type, uint32_t access) {
  TEST_ASSERT_TRUE(vm_region_add(&process, base, 3 * PAGE_SIZE, type,
                                 VM_REGION_FLAG_LAZY | VM_REGION_FLAG_USER | access));
  return vm_region_find(&process, base);
}

void test_lazy_region_types_populate_without_segment_registry(void) {
  vm_region_type_t types[] = {VM_REGION_TEXT, VM_REGION_RODATA, VM_REGION_DATA,
                             VM_REGION_BSS, VM_REGION_HEAP, VM_REGION_STACK, VM_REGION_MMAP};
  for(size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
    vm_region_remove(&process, vm_region_first(&process));
    mapped = false;
    vm_region_t* region = lazy_region(types[i], VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE);
    TEST_ASSERT_TRUE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, true, true, false));
    TEST_ASSERT_EQUAL_size_t(1, region->committed_pages);
  }
  TEST_ASSERT_EQUAL_UINT(0, registration_count);
}

void test_sparse_hole_is_populated_inside_committed_bounds(void) {
  vm_region_t* region = lazy_region(VM_REGION_STACK, VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE);
  region->committed_base = base;
  region->committed_top = base + 3 * PAGE_SIZE;
  region->committed_pages = 2;
  TEST_ASSERT_TRUE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, true, true, false));
  TEST_ASSERT_EQUAL_size_t(3, region->committed_pages);
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, true, true, false));
}

void test_guard_protection_and_invalid_faults_do_not_allocate(void) {
  vm_region_t* region = lazy_region(VM_REGION_GUARD, VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE);
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, true, true, false));
  region->type = VM_REGION_RODATA;
  region->flags = VM_REGION_FLAG_USER | VM_REGION_FLAG_LAZY | VM_REGION_FLAG_READ;
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, true, true, false));
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, false, true, true));
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + PAGE_SIZE, true, false, true, false));
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base - 1, false, false, true, false));
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + region->length, false, false, true, false));
  TEST_ASSERT_FALSE(mapped);
  TEST_ASSERT_EQUAL_size_t(1, process.vm_fault_stats.guard_hits);
  TEST_ASSERT_EQUAL_size_t(3, process.vm_fault_stats.protection_faults);
  TEST_ASSERT_EQUAL_size_t(2, process.vm_fault_stats.invalid_faults);
}

void test_lazy_image_copies_only_segment_bytes_and_zeroes_tail(void) {
  vm_region_t* region = lazy_region(VM_REGION_TEXT, VM_REGION_FLAG_READ | VM_REGION_FLAG_EXEC);
  uint8_t data[] = {1, 2, 3, 4, 5};
  vm_backing_t* backing = vm_backing_create(data, sizeof(data));
  TEST_ASSERT_NOT_NULL(backing);
  TEST_ASSERT_TRUE(vm_region_set_backing(region, backing, base + PAGE_SIZE + 17, 1, 3));
  vm_backing_unref(backing);
  memset(data, 0xff, sizeof(data));
  expected_zero = false;
  expected_writable = false;
  TEST_ASSERT_TRUE(vm_region_handle_fault(&process, base + PAGE_SIZE + 18, false, false, true, true));
  TEST_ASSERT_EACH_EQUAL_UINT8(0, page, 17);
  uint8_t expected[] = {2, 3, 4};
  TEST_ASSERT_EQUAL_MEMORY(expected, page + 17, sizeof(expected));
  TEST_ASSERT_EACH_EQUAL_UINT8(0, page + 20, PAGE_SIZE - 20);
  TEST_ASSERT_TRUE(executable);
}

void test_lazy_allocation_failure_leaves_region_uncommitted(void) {
  vm_region_t* region = lazy_region(VM_REGION_MMAP, VM_REGION_FLAG_WRITE);
  allocation_succeeds = false;
  TEST_ASSERT_FALSE(vm_region_handle_fault(&process, base + PAGE_SIZE, false, true, true, false));
  TEST_ASSERT_EQUAL_size_t(0, region->committed_pages);
  TEST_ASSERT_EQUAL_size_t(1, process.vm_fault_stats.allocation_failures);
}

void test_region_rejects_overlap_overflow_and_invalid_backing(void) {
  vm_region_t* region = lazy_region(VM_REGION_DATA, VM_REGION_FLAG_READ);
  TEST_ASSERT_FALSE(vm_region_add(&process, base + PAGE_SIZE, PAGE_SIZE, VM_REGION_DATA, 0));
  TEST_ASSERT_FALSE(vm_region_add(&process, UINT64_MAX - 1, PAGE_SIZE, VM_REGION_DATA, 0));
  vm_backing_t* backing = vm_backing_create("abc", 3);
  TEST_ASSERT_FALSE(vm_region_set_backing(region, backing, base, 2, 2));
  TEST_ASSERT_FALSE(vm_region_set_backing(region, backing, base - 1, 0, 1));
  vm_backing_unref(backing);
}

static void test_individual_region_allocation_in_fragmented_heap(void) {
  for(unsigned i = 0; i < 256; ++i) { occupied[i] = i % 2; }
  fragmented_heap = true;
  for(unsigned i = 0; i < 128; ++i) {
    TEST_ASSERT_NOT_NULL(vm_region_add(&process, base + i*PAGE_SIZE, PAGE_SIZE, VM_REGION_DATA, 0));
  }
  TEST_ASSERT_NULL(vm_region_add(&process, base + 128*PAGE_SIZE, PAGE_SIZE, VM_REGION_DATA, 0));
  vm_region_remove(&process, vm_region_find(&process, base + 65*PAGE_SIZE));
  TEST_ASSERT_NOT_NULL(vm_region_add(&process, base + 128*PAGE_SIZE, PAGE_SIZE, VM_REGION_DATA, 0));
  while(vm_region_first(&process)) { vm_region_remove(&process, vm_region_first(&process)); }
  for(unsigned i = 0; i < 256; ++i) { TEST_ASSERT_EQUAL_INT(i % 2, occupied[i]); }
  fragmented_heap = false;
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_individual_region_allocation_in_fragmented_heap);
  RUN_TEST(test_lazy_region_types_populate_without_segment_registry);
  RUN_TEST(test_sparse_hole_is_populated_inside_committed_bounds);
  RUN_TEST(test_guard_protection_and_invalid_faults_do_not_allocate);
  RUN_TEST(test_lazy_image_copies_only_segment_bytes_and_zeroes_tail);
  RUN_TEST(test_lazy_allocation_failure_leaves_region_uncommitted);
  RUN_TEST(test_region_rejects_overlap_overflow_and_invalid_backing);

  RUN_TEST(test_grow_down_registration_failure_releases_once);
  RUN_TEST(test_grow_up_registration_failure_releases_once);
  RUN_TEST(test_grow_down_mapping_failure_releases_frame);
  RUN_TEST(test_grow_up_mapping_failure_releases_frame);
  RUN_TEST(test_grow_down_allocation_failure_preserves_region);
  RUN_TEST(test_grow_up_allocation_failure_preserves_region);
  RUN_TEST(test_grow_down_success_keeps_mapping);
  RUN_TEST(test_grow_up_success_keeps_mapping);
  return UNITY_END();
}
