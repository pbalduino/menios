#include <unity.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/vm_region.h>
#include <string.h>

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
  TEST_ASSERT_TRUE(writable);
  TEST_ASSERT_TRUE(user);
  TEST_ASSERT_EACH_EQUAL_UINT8(0, page, sizeof(page));
  mapped_address = address;
  mapped = mapping_succeeds;
  return mapping_succeeds;
}

bool pmm_unmap_page_in_root(phys_addr_t root, virt_addr_t address) {
  TEST_ASSERT_EQUAL_UINT64(process.address_space_root, root);
  TEST_ASSERT_EQUAL_UINT64(mapped_address, address);
  TEST_ASSERT_TRUE(mapped);
  mapped = false;
  unmap_count++;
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
}

void tearDown(void) {}

static void check_growth(uint32_t direction) {
  bool down = direction == VM_REGION_FLAG_GROW_DOWN;
  TEST_ASSERT_TRUE(vm_region_add(&process, base, 2 * PAGE_SIZE,
                                down ? VM_REGION_STACK : VM_REGION_HEAP,
                                direction | VM_REGION_FLAG_WRITE | VM_REGION_FLAG_USER));
  vm_region_t* region = &process.vm_regions[0];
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
  TEST_ASSERT_EQUAL_UINT64(success && down ? base + PAGE_SIZE : initial_base, region->committed_base);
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

int main(void) {
  UNITY_BEGIN();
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
