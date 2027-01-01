#include <kernel/pmm.h>
#include <kernel/allocator_metrics.h>
#include <unity.h>
#include <string.h>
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

enum { MAP_WORKERS = 4, MAP_PAGES = 16 };
static unsigned char ram[128 * PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
struct map_batch {
  phys_addr_t root;
  unsigned index;
  bool remove, success;
  phys_addr_t frames[MAP_PAGES];
};

static void* change_mappings(void* argument) {
  struct map_batch* batch = argument;
  batch->success = true;
  for(size_t i = 0; i < MAP_PAGES; ++i) {
    virt_addr_t va = (batch->index * MAP_PAGES + i + 1) * PAGE_SIZE;
    if(batch->remove) {
      if(!pmm_unmap_page_in_root(batch->root, va)) { batch->success = false; }
    } else {
      phys_addr_t frame = batch->frames[i] = pmm_alloc_pages(1);
      if(!frame || !pmm_map_page_in_root(batch->root, va, frame, true, true)) {
        batch->success = false;
      }
    }
  }
  return NULL;
}

static void test_concurrent_page_table_creation_and_reclamation(void) {
  memset(ram, 0, sizeof(ram));
  pmm_page_bitmap_initialize();
  pmm_set_kernel_offset((virt_addr_t)ram);
  pmm_free_pages(PAGE_SIZE, 127);
  phys_addr_t root = pmm_alloc_pages(1);
  size_t before = free_pages();
  struct map_batch batches[MAP_WORKERS] = {0};
  void* workers[MAP_WORKERS];
  for(unsigned w = 0; w < MAP_WORKERS; ++w) {
    batches[w].root = root;
    batches[w].index = w;
    workers[w] = host_start(change_mappings, &batches[w]);
  }
  for(unsigned w = 0; w < MAP_WORKERS; ++w) { host_join(workers[w]); }
  for(unsigned w = 0; w < MAP_WORKERS; ++w) {
    TEST_ASSERT_TRUE(batches[w].success);
    for(unsigned i = 0; i < MAP_PAGES; ++i) {
      phys_addr_t frame;
      TEST_ASSERT_TRUE(pmm_get_mapping(root, (w * MAP_PAGES + i + 1) * PAGE_SIZE, &frame, NULL, NULL));
      TEST_ASSERT_EQUAL_UINT64(batches[w].frames[i], frame);
    }
    batches[w].remove = true;
    workers[w] = host_start(change_mappings, &batches[w]);
  }
  for(unsigned w = 0; w < MAP_WORKERS; ++w) {
    host_join(workers[w]);
    TEST_ASSERT_TRUE(batches[w].success);
  }
  TEST_ASSERT_EQUAL_size_t(before, free_pages());
  pmm_set_kernel_offset(0);
}

static void test_page_table_allocation_failure_releases_unpublished_path(void) {
  memset(ram, 0, sizeof(ram));
  pmm_set_kernel_offset((virt_addr_t)ram);
  pmm_page_bitmap_initialize();
  phys_addr_t root = PAGE_SIZE, data = 2 * PAGE_SIZE;
  // A fresh root needs three tables; only two frames are available.
  pmm_free_pages(3 * PAGE_SIZE, 2);
  TEST_ASSERT_FALSE(pmm_map_page_with_permissions(root, 0x40000000, data, true, true, false));
  TEST_ASSERT_EQUAL_size_t(2, free_pages());
  TEST_ASSERT_FALSE(pmm_walk_address(root, 0x40000000).pml4_entry->present);
  pmm_free_pages(5 * PAGE_SIZE, 1);
  TEST_ASSERT_TRUE(pmm_map_page_with_permissions(root, 0x40000000, data, true, true, false));
  TEST_ASSERT_TRUE(pmm_remove_mapping_in_root(root, 0x40000000));
  TEST_ASSERT_EQUAL_size_t(3, free_pages());
  pmm_set_kernel_offset(0);
}

static void test_bitmap_physical_limit(void) {
  const phys_addr_t limit = (uint64_t)PAGE_BITMAP_SIZE * PAGE_ROW_SIZE;
  pmm_page_bitmap_initialize();
  bulk_page_bitmap_as_free(limit - PAGE_SIZE, 2 * PAGE_SIZE);
  TEST_ASSERT_EQUAL_size_t(1, free_pages());
  TEST_ASSERT_EQUAL_UINT64(limit - PAGE_SIZE, pmm_alloc_pages(1));
  pmm_free_pages(limit, 1);
  pmm_free_pages(limit - PAGE_SIZE, SIZE_MAX);
  TEST_ASSERT_EQUAL_size_t(0, free_pages());
  TEST_ASSERT_EQUAL_UINT8(PAGE_USED, get_page_status(limit));
}

#ifdef MENIOS_ALLOC_PROFILE
static void test_fragmentation_snapshot_obeys_alignment_and_ceiling(void) {
  pmm_page_bitmap_initialize();
  pmm_free_pages(3 * PAGE_SIZE, 7);
  pmm_free_pages(16 * PAGE_SIZE, 3);
  pmm_metrics_t p;
  pmm_metrics_snapshot(&p, 4, 8 * PAGE_SIZE - 1);
  TEST_ASSERT_EQUAL_UINT(10, p.free_pages);
  TEST_ASSERT_EQUAL_UINT(4, p.largest_run);
  TEST_ASSERT_EQUAL_UINT64(0, pmm_alloc_pages(8));
  pmm_metrics_snapshot(&p, 1, UINT64_MAX);
  TEST_ASSERT_EQUAL_UINT(7, p.largest_run);
  TEST_ASSERT_GREATER_THAN_UINT(0, p.failures);
}
#endif

int main(void) {
  UNITY_BEGIN();
#ifdef MENIOS_ALLOC_PROFILE
  RUN_TEST(test_fragmentation_snapshot_obeys_alignment_and_ceiling);
#endif
  RUN_TEST(test_bitmap_physical_limit);
  RUN_TEST(test_page_table_allocation_failure_releases_unpublished_path);
  RUN_TEST(test_usable_range_counts_only_newly_free_pages);
  RUN_TEST(test_concurrent_reservations_are_disjoint);
  RUN_TEST(test_concurrent_page_table_creation_and_reclamation);
  return UNITY_END();
}
