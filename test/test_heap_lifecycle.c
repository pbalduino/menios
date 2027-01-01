#include <unity.h>
#include "host_sync.h"
#include <string.h>

// Use the real heap implementation; replace only physical mapping operations.
#include "../src/kernel/mem/kmalloc.c"

#define TEST_PAGES 16
static unsigned char storage[TEST_PAGES * PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static bool frames[TEST_PAGES];
static phys_addr_t mappings[TEST_PAGES];
static unsigned allocated_pages;
static unsigned released_pages;
static unsigned duplicate_releases;
static proc_info_t test_process;
proc_info_p current = &test_process;
static _Thread_local bool irq_enabled;
static bool concurrent;
static bool check_irqs;
static unsigned irq_saves;
static unsigned irq_restores;

uint64_t interrupts_save_disable(void) {
  if(!concurrent) TEST_ASSERT_FALSE(spinlock_is_locked(&heap_lock));
  uint64_t flags = irq_enabled ? (1ull << 9) : 0;
  irq_enabled = false;
  __atomic_fetch_add(&irq_saves, 1, __ATOMIC_RELAXED);
  return flags;
}

void interrupts_restore(uint64_t flags) {
  if(!concurrent) TEST_ASSERT_FALSE(spinlock_is_locked(&heap_lock));
  TEST_ASSERT_FALSE(irq_enabled);
  irq_enabled = (flags & (1ull << 9)) != 0;
  __atomic_fetch_add(&irq_restores, 1, __ATOMIC_RELAXED);
}

void memzero(void* ptr, uint64_t size) {
  memset(ptr, 0, size);
}

phys_addr_t read_cr3(void) { return 0x1000; }

phys_addr_t pmm_alloc_pages(size_t count) {
  if(check_irqs) {
    TEST_ASSERT_FALSE(irq_enabled);
    TEST_ASSERT_TRUE(spinlock_is_locked(&heap_lock));
  }
  for(size_t start = 0; start + count <= TEST_PAGES; start++) {
    bool available = true;
    for(size_t i = 0; i < count; i++) {
      if(frames[start + i]) {
        available = false;
      }
    }
    if(available) {
      for(size_t i = 0; i < count; i++) {
        frames[start + i] = true;
      }
      allocated_pages += count;
      return (start + 1) * PAGE_SIZE;
    }
  }
  return 0;
}

void pmm_free_pages(phys_addr_t base, size_t count) {
  size_t start = base / PAGE_SIZE - 1;
  TEST_ASSERT_TRUE(start + count <= TEST_PAGES);
  for(size_t i = 0; i < count; i++) {
    if(!frames[start + i]) {
      duplicate_releases++;
    }
    frames[start + i] = false;
    released_pages++;
  }
}

static unsigned map_calls, fail_map;
bool pmm_map_new_kernel_page(phys_addr_t root, virt_addr_t addr, phys_addr_t phys) {
  (void)root;
  if(++map_calls == fail_map) return false;
  size_t page = (addr - (uintptr_t)storage) / PAGE_SIZE;
  if(page >= TEST_PAGES || mappings[page]) return false;
  mappings[page] = phys;
  return true;
}

bool pmm_remove_mapping_in_root(phys_addr_t root, virt_addr_t addr) {
  (void)root;
  size_t page = (addr - (uintptr_t)storage) / PAGE_SIZE;
  TEST_ASSERT_LESS_THAN_UINT(TEST_PAGES, page);
  if(mappings[page] == 0) {
    return false;
  }
  mappings[page] = 0;
  return true;
}

bool pmm_unmap_page_in_root(phys_addr_t root, virt_addr_t addr) {
  if(check_irqs) {
    TEST_ASSERT_FALSE(irq_enabled);
    TEST_ASSERT_TRUE(spinlock_is_locked(&heap_lock));
  }
  size_t page = (addr - (uintptr_t)storage) / PAGE_SIZE;
  TEST_ASSERT_LESS_THAN_UINT(TEST_PAGES, page);
  phys_addr_t frame = mappings[page];
  if(!pmm_remove_mapping_in_root(root, addr)) {
    return false;
  }
  pmm_free_pages(frame, 1);
  return true;
}

void setUp(void) {
  memset(frames, 0, sizeof(frames));
  memset(mappings, 0, sizeof(mappings));
  memset(&test_process, 0, sizeof(test_process));
  allocated_pages = released_pages = duplicate_releases = 0;
  irq_enabled = true;
  check_irqs = false;
  irq_saves = irq_restores = 0;
  fail_map = map_calls = 0;
  heap_initialize(storage, PAGE_SIZE);
  // Supply writable host addresses for the kernel's normally high virtual heap.
  heap_next_vaddr = (uintptr_t)storage + PAGE_SIZE;
}

void tearDown(void) {
  TEST_ASSERT_EQUAL_UINT(0, duplicate_releases);
  TEST_ASSERT_EQUAL_UINT(irq_saves, irq_restores);
}

static void test_cache_alignment_ownership_and_drain(void) {
  object_cache_t cache = {0}, other = {0};
  TEST_ASSERT_FALSE(object_cache_init(&cache, 31, 7));
  TEST_ASSERT_TRUE(object_cache_init(&cache, 31, 64));
  TEST_ASSERT_TRUE(object_cache_init(&other, 31, 64));
  void* objects[128];
  for(unsigned i = 0; i < 128; ++i) {
    objects[i] = object_cache_alloc(&cache);
    TEST_ASSERT_NOT_NULL(objects[i]);
    TEST_ASSERT_EQUAL_UINT(0, (uintptr_t)objects[i] % 64);
    memset(objects[i], i, 31);
  }
  TEST_ASSERT_FALSE(object_cache_destroy(&cache));
  TEST_ASSERT_FALSE(object_cache_free(&other, objects[0]));
  TEST_ASSERT_FALSE(object_cache_free(&cache, (uint8_t*)objects[0]+1));
  TEST_ASSERT_FALSE(object_cache_free(&cache, (void*)0x23456));
  for(unsigned i = 0; i < 128; ++i) {
    TEST_ASSERT_EQUAL_UINT8(i, ((uint8_t*)objects[i])[30]);
    TEST_ASSERT_TRUE(object_cache_free(&cache, objects[i]));
  }
  TEST_ASSERT_FALSE(object_cache_free(&cache, objects[127]));
  TEST_ASSERT_EQUAL_UINT(1, cache.pages);
  object_cache_drain(&cache);
  TEST_ASSERT_EQUAL_UINT(0, cache.pages);
  fail_map = map_calls + 1;
  TEST_ASSERT_NULL(object_cache_alloc(&cache));
  TEST_ASSERT_EQUAL_UINT(0, cache.live);
  TEST_ASSERT_EQUAL_UINT(0, page_ranges);
  TEST_ASSERT_TRUE(object_cache_destroy(&cache));
  TEST_ASSERT_TRUE(object_cache_destroy(&other));
}

static void test_scattered_growth_and_mapping_rollback(void) {
  for(size_t i = 1; i < TEST_PAGES; i += 2) frames[i] = true;
  for(fail_map = 1; fail_map <= 3; ++fail_map) {
    map_calls = 0;
    TEST_ASSERT_FALSE(heap_grow(3 * PAGE_SIZE));
    TEST_ASSERT_EQUAL_UINT(allocated_pages, released_pages);
    TEST_ASSERT_EQUAL_UINT(0, page_ranges);
    TEST_ASSERT_EQUAL_HEX64((uintptr_t)storage + PAGE_SIZE, heap_next_vaddr);
  }
  fail_map = 0;
  for(unsigned available = 0; available < 3; ++available) {
    memset(frames, 1, sizeof(frames));
    for(unsigned i = 0; i < available; ++i) frames[2*i] = false;
    TEST_ASSERT_FALSE(heap_grow(3 * PAGE_SIZE));
    TEST_ASSERT_EQUAL_UINT(allocated_pages, released_pages);
    TEST_ASSERT_EQUAL_UINT(0, page_ranges);
  }
  for(size_t i = 0; i < TEST_PAGES; ++i) frames[i] = (i % 2) != 0;
  uint8_t* large = kmalloc(2 * PAGE_SIZE);
  TEST_ASSERT_NOT_NULL(large);
  TEST_ASSERT_EQUAL_UINT(2 * PAGE_SIZE, mappings[2] - mappings[1]);
  memset(large, 0xad, 2 * PAGE_SIZE);
  uint8_t* bigger = krealloc(large, 3 * PAGE_SIZE);
  TEST_ASSERT_NOT_NULL(bigger);
  for(size_t i = 0; i < 2 * PAGE_SIZE; ++i) TEST_ASSERT_EQUAL_HEX8(0xad, bigger[i]);
  kfree(bigger);
  TEST_ASSERT_EQUAL_UINT(0, page_ranges);
  TEST_ASSERT_EQUAL_UINT(allocated_pages, released_pages);
}

void test_descriptor_exhaustion_releases_frames_once_and_reuses_span(void) {
  memset(heap_region_used, 1, sizeof(heap_region_used));
  TEST_ASSERT_FALSE(heap_grow(2 * PAGE_SIZE));
  TEST_ASSERT_EQUAL_UINT(2, allocated_pages);
  TEST_ASSERT_EQUAL_UINT(2, released_pages);
  TEST_ASSERT_EQUAL_UINT(0, duplicate_releases);
  TEST_ASSERT_EQUAL_UINT(1, heap_get_stats().region_count);
  TEST_ASSERT_NULL(heap->next);
  TEST_ASSERT_EQUAL_HEX64(0, mappings[1]);
  TEST_ASSERT_EQUAL_HEX64(0, mappings[2]);

  memset(heap_region_used + 1, 0, sizeof(heap_region_used) - sizeof(heap_region_used[0]));
  TEST_ASSERT_EQUAL_UINT(KHEAP_SIZE, heap_get_stats().reserved_bytes);
  TEST_ASSERT_EQUAL_UINT(0, heap_get_stats().committed_bytes);
  TEST_ASSERT_EQUAL_UINT(released_pages, heap_get_stats().released_pages);
  TEST_ASSERT_TRUE(heap_grow(2 * PAGE_SIZE));
  TEST_ASSERT_EQUAL_UINT(2 * PAGE_SIZE, heap_get_stats().committed_bytes);
  TEST_ASSERT_EQUAL_PTR(storage + PAGE_SIZE, heap_tail);
  TEST_ASSERT_EQUAL_UINT(2, heap_get_stats().region_count);
  heap_release_region_if_unused(heap_tail);
  TEST_ASSERT_EQUAL_UINT(0, heap_get_stats().committed_bytes);
  TEST_ASSERT_EQUAL_UINT(released_pages, heap_get_stats().released_pages);
  TEST_ASSERT_EQUAL_UINT(allocated_pages, released_pages);
}

void test_free_does_not_merge_across_region_boundaries(void) {
  uint8_t* live = kmalloc(64);
  memset(live, 0x5a, 64);
  void* managed = kmalloc(PAGE_SIZE - HEAP_HEADER_SIZE);
  TEST_ASSERT_NOT_NULL(managed);
  TEST_ASSERT_EQUAL_UINT(2, heap_get_stats().region_count);
  kfree(managed);
  TEST_ASSERT_EQUAL_UINT(1, heap_get_stats().region_count);
  TEST_ASSERT_EQUAL_UINT(1, released_pages);
  for(size_t i = 0; i < 64; i++) {
    TEST_ASSERT_EQUAL_HEX8(0x5a, live[i]);
  }
  kfree(live);
  TEST_ASSERT_EQUAL_UINT(PAGE_SIZE - HEAP_HEADER_SIZE, heap->size);
}

void test_compactor_preserves_region_boundaries(void) {
  TEST_ASSERT_TRUE(heap_grow(PAGE_SIZE));
  heap_freed = true;
  heap_compactor();
  TEST_ASSERT_NOT_NULL(heap->next);
  if(heap->next == NULL) {
    return;
  }
  TEST_ASSERT_EQUAL_UINT(PAGE_SIZE - HEAP_HEADER_SIZE, heap->size);
  TEST_ASSERT_EQUAL_UINT(PAGE_SIZE - HEAP_HEADER_SIZE, heap->next->size);
  heap_release_region_if_unused(heap->next);
  TEST_ASSERT_EQUAL_UINT(allocated_pages, released_pages);
}

void test_oversized_allocations_fail_without_changing_heap(void) {
  const size_t sizes[] = { SIZE_MAX, SIZE_MAX - 15, SIZE_MAX - HEAP_HEADER_SIZE,
                          KHEAP_SIZE, KHEAP_SIZE - HEAP_HEADER_SIZE + 1 };
  heap_stats_t before = heap_get_stats();
  for(size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    current->err_no = 0;
    TEST_ASSERT_NULL(kmalloc(sizes[i]));
    TEST_ASSERT_EQUAL_INT(ENOMEM, current->err_no);
  }
  TEST_ASSERT_FALSE(heap_grow(SIZE_MAX));
  TEST_ASSERT_EQUAL_UINT64(before.free_bytes, heap_get_stats().free_bytes);
  TEST_ASSERT_EQUAL_UINT(0, allocated_pages);
}

void test_failed_realloc_preserves_original_allocation(void) {
  uint8_t* ptr = kmalloc(64);
  memset(ptr, 0xa5, 64);
  TEST_ASSERT_NULL(krealloc(ptr, SIZE_MAX));
  TEST_ASSERT_EQUAL_INT(ENOMEM, current->err_no);
  for(size_t i = 0; i < 64; i++) {
    TEST_ASSERT_EQUAL_HEX8(0xa5, ptr[i]);
  }
  TEST_ASSERT_EQUAL_INT(HEAP_USED, ((heap_node_p)(ptr - HEAP_HEADER_SIZE))->status);
  kfree(ptr);
}

void test_calloc_clears_reused_memory_after_compaction(void) {
  uint8_t* dirty = kmalloc(64);
  uint8_t* live = kmalloc(64);
  memset(dirty, 0xaa, 64);
  memset(live, 0xbb, 64);
  kfree(dirty);
  heap_compactor();
  uint8_t* zeroed = kcalloc(8, 8);
  TEST_ASSERT_EQUAL_PTR(dirty, zeroed);
  for(size_t i = 0; i < 64; i++) {
    TEST_ASSERT_EQUAL_HEX8(0, zeroed[i]);
    TEST_ASSERT_EQUAL_HEX8(0xbb, live[i]);
  }
  kfree(zeroed);
  kfree(live);
}

void test_heap_locks_preserve_interrupt_state_on_success_and_failure(void) {
  check_irqs = true;
  for(unsigned enabled = 0; enabled < 2; enabled++) {
    irq_enabled = enabled;
    void* first = kmalloc(PAGE_SIZE - HEAP_HEADER_SIZE);
    void* second = kmalloc(PAGE_SIZE - HEAP_HEADER_SIZE);
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
    TEST_ASSERT_EQUAL_PTR(first, krealloc(first, 16));
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
    kfree(second);
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
    kfree(first);
    kfree(first); // The unmanaged boot region remains mapped: exercise rejection.
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
    heap_compactor();
    heap_compactor(); // Also cover the no-work early return.
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
    TEST_ASSERT_EQUAL_UINT(1, heap_get_stats().region_count);
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
    TEST_ASSERT_NULL(kmalloc(KHEAP_SIZE - HEAP_HEADER_SIZE));
    TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
  }
  TEST_ASSERT_GREATER_THAN_UINT(0, irq_saves);
}

void test_invalid_free_diagnostics_preserve_heap_and_record_origin(void) {
  void* valid = kmalloc(64);
  heap_stats_t before = heap_get_stats();
  for(unsigned i = 0; i < 10; i++) {
    kfree((void*)0x10);
  }
  kfree((uint8_t*)valid + 1);
  heap_diagnostics_t diagnostics = heap_get_diagnostics();
  TEST_ASSERT_EQUAL_UINT64(11, diagnostics.invalid_frees);
  TEST_ASSERT_EQUAL_HEX64((uintptr_t)valid + 1, diagnostics.last_pointer);
  TEST_ASSERT_NOT_EQUAL(0, diagnostics.last_caller);
  TEST_ASSERT_EQUAL_INT(HEAP_DIAG_INVALID_FREE, diagnostics.last_kind);
  TEST_ASSERT_EQUAL_UINT64(before.used_bytes, heap_get_stats().used_bytes);
  TEST_ASSERT_EQUAL_INT(EINVAL, current->err_no);
  kfree(valid);
  kfree(valid);
  TEST_ASSERT_NULL(krealloc(valid, 128));
  diagnostics = heap_get_diagnostics();
  TEST_ASSERT_EQUAL_UINT64(1, diagnostics.double_frees);
  TEST_ASSERT_EQUAL_UINT64(1, diagnostics.invalid_reallocs);
  TEST_ASSERT_EQUAL_INT(HEAP_DIAG_INVALID_REALLOC, diagnostics.last_kind);
}

#ifdef MENIOS_HEAP_VERIFY_POINTERS
void test_debug_validation_rejects_forged_interior_header(void) {
  uint8_t* allocation = kmalloc(256);
  heap_node_p forged = (heap_node_p)(allocation + 16);
  memset(forged, 0, HEAP_HEADER_SIZE);
  forged->magic = HEAP_MAGIC;
  forged->status = HEAP_USED;
  forged->size = 16;
  kfree(forged->data);
  TEST_ASSERT_EQUAL_UINT64(1, heap_get_diagnostics().invalid_frees);
  TEST_ASSERT_EQUAL_INT(HEAP_USED, ((heap_node_p)(allocation - HEAP_HEADER_SIZE))->status);
  kfree(allocation);
}
#endif

void test_heap_profile_tracks_requests_without_affecting_allocations(void) {
  void* first = kmalloc(17);
  void* second = kcalloc(2, 40);
  menios_alloc_profile_t summary;
  menios_alloc_record_t records[2];
  int copied = heap_profile_snapshot(&summary, records, 2);
#ifdef MENIOS_ALLOC_PROFILE
  TEST_ASSERT_TRUE(summary.enabled);
  TEST_ASSERT_EQUAL_INT(2, copied);
  TEST_ASSERT_EQUAL_UINT(97, summary.tracked_live_bytes);
  TEST_ASSERT_NOT_EQUAL(0, records[0].caller);
  TEST_ASSERT_NOT_EQUAL(records[0].caller, records[1].caller);
  TEST_ASSERT_EQUAL_UINT(1, summary.size_histogram[1]);
  TEST_ASSERT_EQUAL_UINT(1, summary.size_histogram[3]);
#else
  TEST_ASSERT_FALSE(summary.enabled);
  TEST_ASSERT_EQUAL_INT(0, copied);
#endif
  TEST_ASSERT_EQUAL_PTR(first, krealloc(first, 8));
  TEST_ASSERT_NULL(krealloc(second, SIZE_MAX));
  heap_profile_snapshot(&summary, records, 2);
#ifdef MENIOS_ALLOC_PROFILE
  TEST_ASSERT_EQUAL_UINT(88, summary.tracked_live_bytes);
  TEST_ASSERT_EQUAL_UINT(97, summary.peak_tracked_bytes);
#endif
  kfree(first);
  kfree(second);
  heap_profile_snapshot(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_allocations);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_bytes);
  TEST_ASSERT_EQUAL_INT(-EINVAL, heap_profile_snapshot(NULL, NULL, 0));
}

#ifdef MENIOS_ALLOC_PROFILE
static void test_metrics_survive_record_overflow_and_reallocation(void) {
  alloc_distribution_t d = {0};
  for(unsigned i = 0; i < 100; ++i) alloc_observe(&d, i);
  TEST_ASSERT_EQUAL_UINT(63, alloc_percentile(&d, 50));
  TEST_ASSERT_EQUAL_UINT(99, alloc_percentile(&d, 99));
  d.samples = d.bins[0] = UINT64_MAX;
  alloc_observe(&d, 0);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, d.samples);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, d.bins[0]);
  void* slots[MENIOS_PROFILE_CAPACITY + 8];
  for(unsigned i = 0; i < MENIOS_PROFILE_CAPACITY + 8; ++i) slots[i] = kmalloc(17);
  TEST_ASSERT_EQUAL_PTR(slots[0], krealloc(slots[0], 5));
  TEST_ASSERT_NULL(kmalloc(SIZE_MAX));
  heap_metrics_t before, after;
  heap_metrics_snapshot(&before);
  heap_metrics_snapshot(&after);
  TEST_ASSERT_EQUAL_UINT64(sizeof(slots)/sizeof(slots[0]) * 17 - 12, before.live_requested);
  TEST_ASSERT_EQUAL_UINT64(before.live_requested + 12, after.peak_requested);
  TEST_ASSERT_EQUAL_UINT64(1, after.failures);
  TEST_ASSERT_EQUAL_UINT64(1, after.reallocs);
  for(unsigned i = 0; i < MENIOS_PROFILE_CAPACITY + 8; ++i) kfree(slots[i]);
  heap_metrics_snapshot(&after);
  TEST_ASSERT_EQUAL_UINT64(0, after.live_requested);
  TEST_ASSERT_EQUAL_UINT64(after.grows, after.retires);
}

void test_full_profile_table_does_not_limit_heap_allocations(void) {
  void* pointers[MENIOS_PROFILE_CAPACITY + 8];
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY + 8; i++) {
    pointers[i] = kmalloc(16);
    TEST_ASSERT_NOT_NULL(pointers[i]);
  }
  menios_alloc_profile_t summary;
  heap_profile_snapshot(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(MENIOS_PROFILE_CAPACITY, summary.tracked_live_allocations);
  TEST_ASSERT_EQUAL_UINT(8, summary.dropped_records);
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY + 8; i++) {
    kfree(pointers[i]);
  }
  heap_profile_snapshot(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_allocations);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_bytes);
}
#endif

static void test_many_small_allocations(void) {
  void* live[1024];
  for(size_t i = 0; i < 1024; ++i) {
    live[i] = kmalloc(16);
    TEST_ASSERT_NOT_NULL(live[i]);
    memset(live[i], i, 16);
  }
  heap_stats_t stats = heap_get_stats();
  printf("small1024 requested=16384 committed=%lu slab_pages=%lu capacity=%lu\n",
         (unsigned long)stats.committed_bytes, (unsigned long)stats.slab_pages,
         (unsigned long)stats.slab_capacity);
#ifdef MENIOS_KERNEL_SLAB
  TEST_ASSERT_EQUAL_UINT(1024, stats.slab_live);
  TEST_ASSERT_TRUE(stats.committed_bytes < 8 * PAGE_SIZE);
#endif
  for(size_t i = 0; i < 1024; ++i) {
    TEST_ASSERT_EQUAL_UINT8((uint8_t)i, ((uint8_t*)live[i])[15]);
    kfree(live[i]);
  }
  heap_compactor();
  TEST_ASSERT_EQUAL_UINT(0, heap_get_stats().committed_bytes);
}

#ifdef MENIOS_KERNEL_SLAB
static void test_generic_class_transitions_and_fallback(void) {
  const size_t sizes[] = {1,15,16,17,31,32,33,63,64,65};
  for(size_t i = 0; i < sizeof(sizes)/sizeof(sizes[0]); ++i) {
    uint8_t* p = kcalloc(1, sizes[i]);
    TEST_ASSERT_NOT_NULL(p);
    for(size_t j = 0; j < sizes[i]; ++j) TEST_ASSERT_EQUAL_UINT8(0, p[j]);
    memset(p, 0x5a, sizes[i]);
    uint8_t* moved = krealloc(p, 80);
    TEST_ASSERT_NOT_NULL(moved);
    TEST_ASSERT_NULL(krealloc(moved, SIZE_MAX));
    for(size_t j = 0; j < sizes[i]; ++j) TEST_ASSERT_EQUAL_HEX8(0x5a, moved[j]);
    kfree(moved);
  }
  uint8_t* p = kmalloc(17);
  kfree(p+1);
  kfree(p);
  kfree(p);
  TEST_ASSERT_EQUAL_UINT64(1, heap_get_diagnostics().invalid_frees);
  TEST_ASSERT_EQUAL_UINT64(1, heap_get_diagnostics().double_frees);
  heap_compactor();
  fail_map = map_calls + 1;
  p = kmalloc(16);
  TEST_ASSERT_NOT_NULL(p);
  TEST_ASSERT_NULL(slab_lookup(p));
  kfree(p);
}

static void* release_batch(void* ptr) {
  void** slots = ptr;
  for(unsigned i = 0; i < 64; ++i) kfree(slots[i]);
  return NULL;
}

static void test_cross_thread_slab_reclamation(void) {
  void* slots[256];
  for(unsigned i = 0; i < 256; ++i) slots[i] = kmalloc(32);
  void* workers[4];
  concurrent = true;
  for(unsigned i = 0; i < 4; ++i) workers[i] = host_start(release_batch, slots + 64*i);
  for(unsigned i = 0; i < 4; ++i) host_join(workers[i]);
  concurrent = false;
  TEST_ASSERT_EQUAL_UINT(0, heap_get_stats().slab_live);
  heap_compactor();
  TEST_ASSERT_EQUAL_UINT(0, page_ranges);
}
#endif

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_many_small_allocations);
  RUN_TEST(test_cache_alignment_ownership_and_drain);
#ifdef MENIOS_KERNEL_SLAB
  RUN_TEST(test_generic_class_transitions_and_fallback);
  RUN_TEST(test_cross_thread_slab_reclamation);
#else
  RUN_TEST(test_scattered_growth_and_mapping_rollback);
  RUN_TEST(test_descriptor_exhaustion_releases_frames_once_and_reuses_span);
  RUN_TEST(test_free_does_not_merge_across_region_boundaries);
  RUN_TEST(test_compactor_preserves_region_boundaries);
  RUN_TEST(test_oversized_allocations_fail_without_changing_heap);
  RUN_TEST(test_failed_realloc_preserves_original_allocation);
  RUN_TEST(test_calloc_clears_reused_memory_after_compaction);
  RUN_TEST(test_heap_locks_preserve_interrupt_state_on_success_and_failure);
  RUN_TEST(test_invalid_free_diagnostics_preserve_heap_and_record_origin);
  RUN_TEST(test_heap_profile_tracks_requests_without_affecting_allocations);
#ifdef MENIOS_ALLOC_PROFILE
  RUN_TEST(test_metrics_survive_record_overflow_and_reallocation);
  RUN_TEST(test_full_profile_table_does_not_limit_heap_allocations);
#endif
#ifdef MENIOS_HEAP_VERIFY_POINTERS
  RUN_TEST(test_debug_validation_rejects_forged_interior_header);
#endif
#endif
  return UNITY_END();
}
