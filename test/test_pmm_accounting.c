#include <kernel/pmm.h>
#include <unity.h>
#include "host_sync.h"

// Boot initializes the bitmap before marking usable physical ranges free.
void pmm_page_bitmap_initialize(void);
void bulk_page_bitmap_as_free(uint64_t base, uint64_t size);

void setUp(void) {}
void tearDown(void) {}

static size_t free_pages(void) {
  pmm_stats_t stats;
  pmm_get_stats(&stats);
  return stats.free_pages;
}

static void test_usable_range_counts_only_newly_free_pages(void) {
  pmm_page_bitmap_initialize();
  phys_addr_t base = PAGE_ROW_SIZE;
  pmm_free_pages(base, 3);
  TEST_ASSERT_EQUAL_size_t(3, free_pages());

  // Bulk initialization traverses a mixed row, a full row and a partial row.
  size_t count = 2 * 64 + 5;
  bulk_page_bitmap_as_free(base, count * PAGE_SIZE);
  TEST_ASSERT_EQUAL_size_t(count, free_pages());
  TEST_ASSERT_EQUAL_UINT64(base, pmm_alloc_pages(count));
  TEST_ASSERT_EQUAL_size_t(0, free_pages());
  pmm_free_pages(base, count);
  TEST_ASSERT_EQUAL_size_t(count, free_pages());
}

static void* allocate_batch(void* output) {
  phys_addr_t* pages = output;
  for(unsigned i = 0; i < 64; ++i) { pages[i] = pmm_alloc_pages(1); }
  return NULL;
}

static void test_concurrent_reservations_are_disjoint(void) {
  phys_addr_t pages[4][64];
  void* workers[4];
  bool seen[256] = {0};
  pmm_page_bitmap_initialize();
  pmm_free_pages(PAGE_SIZE, 256);
  for(unsigned t = 0; t < 4; ++t) { workers[t] = host_start(allocate_batch, pages[t]); }
  for(unsigned t = 0; t < 4; ++t) { host_join(workers[t]); }
  for(unsigned t = 0; t < 4; ++t) {
    for(unsigned i = 0; i < 64; ++i) {
      size_t index = pages[t][i] / PAGE_SIZE - 1;
      TEST_ASSERT_LESS_THAN_UINT(256, index);
      TEST_ASSERT_FALSE(seen[index]);
      seen[index] = true;
    }
  }
  TEST_ASSERT_EQUAL_size_t(0, free_pages());
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_usable_range_counts_only_newly_free_pages);
  RUN_TEST(test_concurrent_reservations_are_disjoint);
  return UNITY_END();
}
