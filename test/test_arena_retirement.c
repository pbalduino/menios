#include <unity.h>

// Keep the host runtime's allocator separate from the allocator under test.
#define malloc arena_test_malloc
#define free arena_test_free
#define calloc arena_test_calloc
#define realloc arena_test_realloc
#define reallocarray arena_test_reallocarray
#define aligned_alloc arena_test_aligned_alloc
#define posix_memalign arena_test_posix_memalign
#define malloc_usable_size arena_test_malloc_usable_size
#define mmap arena_test_mmap
#define munmap arena_test_munmap
#include "../user/libc/stdlib.c"

#define MAPPING_COUNT 3
#define MAPPING_SIZE (ARENA_INITIAL_SIZE + 4096)
static uint8_t mappings[MAPPING_COUNT][MAPPING_SIZE] __attribute__((aligned(4096)));
static bool mapped[MAPPING_COUNT];
static size_t mapping_lengths[MAPPING_COUNT];
static unsigned unmap_attempts;
static bool fail_unmap;
static int test_errno;

int* __menios_errno_location(void) { return &test_errno; }

void* arena_test_mmap(void* addr, size_t size, int prot, int flags, int fd, off_t offset) {
  (void)addr;
  (void)prot;
  (void)flags;
  (void)fd;
  (void)offset;
  if(size > MAPPING_SIZE) {
    return MAP_FAILED;
  }
  for(size_t i = 0; i < MAPPING_COUNT; i++) {
    if(!mapped[i]) {
      mapped[i] = true;
      mapping_lengths[i] = size;
      return mappings[i];
    }
  }
  return MAP_FAILED;
}

int arena_test_munmap(void* addr, size_t size) {
  unmap_attempts++;
  if(fail_unmap) {
    return -1;
  }
  for(size_t i = 0; i < MAPPING_COUNT; i++) {
    if(addr == mappings[i]) {
      TEST_ASSERT_TRUE(mapped[i]);
      TEST_ASSERT_EQUAL_UINT64(mapping_lengths[i], size);
      mapped[i] = false;
      // Poison metadata immediately, exposing reads after a successful unmap.
      memset(addr, 0xa5, 4096);
      return 0;
    }
  }
  TEST_FAIL_MESSAGE("unmapping an unknown arena");
  return -1;
}

void setUp(void) {
  __menios_allocator_reset();
  memset(mapped, 0, sizeof(mapped));
  unmap_attempts = 0;
  fail_unmap = false;
}

void tearDown(void) {}

static void* allocate_arena_block(void) {
  // Consume a root block without the host-only direct-mapping threshold.
  block_header_t* block = buddy_allocate_block(ARENA_INITIAL_SIZE - sizeof(block_header_t));
  TEST_ASSERT_NOT_NULL(block);
  return block ? block_payload(block) : NULL;
}

static void assert_arena_count(unsigned expected) {
  unsigned actual = 0;
  for(size_t i = 0; i < MAPPING_COUNT; i++) {
    actual += mapped[i];
  }
  TEST_ASSERT_EQUAL_UINT(expected, actual);
  menios_malloc_stats_t stats;
  TEST_ASSERT_EQUAL_INT(0, menios_malloc_stats(&stats));
  TEST_ASSERT_EQUAL_UINT(expected, stats.arena_count);
}

void test_retirement_releases_oldest_arena_and_keeps_live_payload(void) {
  void* first = allocate_arena_block();
  uint8_t* second = allocate_arena_block();
  second[0] = 0x5a;
  second[4096] = 0xa5;
  free(first);
  assert_arena_count(1);
  TEST_ASSERT_EQUAL_HEX8(0x5a, second[0]);
  TEST_ASSERT_EQUAL_HEX8(0xa5, second[4096]);
  free(second);
  assert_arena_count(1);
  TEST_ASSERT_EQUAL_UINT(1, unmap_attempts);
}

void test_retirement_unlinks_newest_and_middle_arenas(void) {
  void* first = allocate_arena_block();
  void* second = allocate_arena_block();
  void* third = allocate_arena_block();
  free(second);
  assert_arena_count(2);
  free(third);
  assert_arena_count(1);
  free(first);
  assert_arena_count(1);
  TEST_ASSERT_EQUAL_UINT(2, unmap_attempts);
}

void test_unmap_failure_keeps_arena_available_for_reuse(void) {
  void* first = allocate_arena_block();
  void* second = allocate_arena_block();
  fail_unmap = true;
  free(first);
  assert_arena_count(2);
  TEST_ASSERT_EQUAL_UINT(1, unmap_attempts);
  void* reused = allocate_arena_block();
  TEST_ASSERT_EQUAL_PTR(first, reused);
  fail_unmap = false;
  free(reused);
  assert_arena_count(1);
  free(second);
}

void test_repeated_growth_recovers_after_mapping_exhaustion(void) {
  for(unsigned i = 0; i < 8; i++) {
    void* first = allocate_arena_block();
    void* second = allocate_arena_block();
    void* third = allocate_arena_block();
    errno = 0;
    TEST_ASSERT_NULL(buddy_allocate_block(ARENA_INITIAL_SIZE - sizeof(block_header_t)));
    TEST_ASSERT_EQUAL_INT(ENOMEM, errno);
    free(second);
    assert_arena_count(2);
    void* replacement = allocate_arena_block();
    TEST_ASSERT_NOT_NULL(replacement);
    free(first);
    free(third);
    free(replacement);
    assert_arena_count(1);
  }
}

void test_partially_used_arena_stays_mapped_until_last_free(void) {
  size_t half_payload = ARENA_INITIAL_SIZE / 2 - sizeof(block_header_t);
  block_header_t* first = buddy_allocate_block(half_payload);
  block_header_t* second = buddy_allocate_block(half_payload);
  void* other_arena = allocate_arena_block();
  free(block_payload(first));
  assert_arena_count(2);
  TEST_ASSERT_EQUAL_UINT(0, unmap_attempts);
  TEST_ASSERT_EQUAL_INT(BUDDY_FLAG_USED, second->buddy_flags);
  free(block_payload(second));
  assert_arena_count(1);
  free(other_arena);
}

#ifndef MENIOS_DISABLE_SLAB
void test_small_allocations_use_dense_slabs_and_release_excess(void) {
  uint8_t* objects[1024];
  for(size_t i = 0; i < 1024; i++) {
    objects[i] = malloc(16);
    TEST_ASSERT_NOT_NULL(objects[i]);
    TEST_ASSERT_EQUAL_UINT(0, (uintptr_t)objects[i] % 16);
    TEST_ASSERT_EQUAL_UINT(16, malloc_usable_size(objects[i]));
    memset(objects[i], (uint8_t)i, 16);
  }
  menios_malloc_stats_t stats;
  menios_malloc_stats(&stats);
  TEST_ASSERT_EQUAL_UINT(1024, stats.slab_live_objects);
  // Buddy alone needs at least 1024 * 128 bytes. Include slab metadata here.
  TEST_ASSERT_LESS_THAN_UINT(32768, stats.slab_reserved_bytes);
  for(size_t i = 0; i < 1024; i++) {
    for(size_t byte = 0; byte < 16; byte++) {
      TEST_ASSERT_EQUAL_HEX8((uint8_t)i, objects[i][byte]);
    }
    free(objects[i]);
  }
  menios_malloc_stats(&stats);
  TEST_ASSERT_EQUAL_UINT(0, stats.slab_live_objects);
  TEST_ASSERT_EQUAL_UINT(1, stats.slab_count);
  TEST_ASSERT_EQUAL_UINT(4096, stats.slab_reserved_bytes);
}

void test_slab_classes_realloc_and_calloc_preserve_data(void) {
  const size_t sizes[] = {1, 16, 17, 32, 33, 64, 65, 128, 129, 256, 257, 512, 513, 1024};
  for(size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    uint8_t* ptr = calloc(sizes[i], 1);
    TEST_ASSERT_NOT_NULL(ptr);
    TEST_ASSERT_TRUE(malloc_usable_size(ptr) >= sizes[i]);
    for(size_t byte = 0; byte < sizes[i]; byte++) {
      TEST_ASSERT_EQUAL_HEX8(0, ptr[byte]);
      ptr[byte] = 0x5a;
    }
    uint8_t* grown = realloc(ptr, 2048);
    TEST_ASSERT_NOT_NULL(grown);
    for(size_t byte = 0; byte < sizes[i]; byte++) {
      TEST_ASSERT_EQUAL_HEX8(0x5a, grown[byte]);
    }
    TEST_ASSERT_EQUAL_PTR(grown, realloc(grown, 1));
    free(grown);
  }
  menios_malloc_stats_t stats;
  menios_malloc_stats(&stats);
  TEST_ASSERT_EQUAL_UINT(0, stats.slab_live_objects);
  TEST_ASSERT_EQUAL_UINT(7, stats.slab_count);
}

void test_slab_invalid_and_duplicate_free_do_not_release_live_neighbor(void) {
  uint8_t* first = malloc(32);
  uint8_t* second = malloc(32);
  memset(second, 0x5a, 32);
  menios_malloc_stats_t before, after;
  menios_malloc_stats(&before);
  free(first + 1);
  TEST_ASSERT_EQUAL_INT(EINVAL, errno);
  TEST_ASSERT_EQUAL_UINT(32, malloc_usable_size(first));
  free(first);
  __menios_buddy_debug_abort_on_double_free(false);
  free(first);
  __menios_buddy_debug_abort_on_double_free(true);
  menios_malloc_stats(&after);
  TEST_ASSERT_EQUAL_UINT(before.double_free_attempts + 1, after.double_free_attempts);
  TEST_ASSERT_EQUAL_UINT(before.invalid_free_attempts + 1, after.invalid_free_attempts);
  for(size_t i = 0; i < 32; i++) {
    TEST_ASSERT_EQUAL_HEX8(0x5a, second[i]);
  }
  free(second);
}
#endif

void test_profile_covers_slab_buddy_direct_and_realloc_requests(void) {
  void* small = malloc(17);
  void* medium = calloc(2, 1024);
  void* aligned = aligned_alloc(4096, 4096);
  TEST_ASSERT_NOT_NULL(aligned);
  menios_alloc_profile_t summary;
  menios_alloc_record_t records[3];
  int copied = menios_malloc_profile(&summary, records, 3);
#ifdef MENIOS_ALLOC_PROFILE
  TEST_ASSERT_TRUE(summary.enabled);
  TEST_ASSERT_EQUAL_INT(3, copied);
  TEST_ASSERT_EQUAL_UINT(6161, summary.tracked_live_bytes);
  TEST_ASSERT_NOT_EQUAL(0, records[0].caller);
  TEST_ASSERT_NOT_EQUAL(records[0].caller, records[1].caller);
  TEST_ASSERT_EQUAL_UINT(1, summary.size_histogram[1]);
#else
  TEST_ASSERT_FALSE(summary.enabled);
  TEST_ASSERT_EQUAL_INT(0, copied);
#endif
  TEST_ASSERT_EQUAL_PTR(small, realloc(small, 3));
  medium = realloc(medium, 8192);
  TEST_ASSERT_NOT_NULL(medium);
  TEST_ASSERT_NULL(realloc(medium, SIZE_MAX));
  menios_malloc_profile(&summary, records, 3);
#ifdef MENIOS_ALLOC_PROFILE
  TEST_ASSERT_EQUAL_UINT(12291, summary.tracked_live_bytes);
  TEST_ASSERT_EQUAL_UINT(3, summary.tracked_live_allocations);
#endif
  // A failed direct unmap must leave the allocation and profile intact.
  fail_unmap = true;
  free(aligned);
  menios_malloc_profile(&summary, records, 3);
#ifdef MENIOS_ALLOC_PROFILE
  TEST_ASSERT_EQUAL_INT(3, summary.tracked_live_allocations);
#endif
  fail_unmap = false;
  free(aligned);
  free(small);
  free(medium);
  menios_malloc_profile(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_allocations);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_bytes);
  TEST_ASSERT_EQUAL_INT(-1, menios_malloc_profile(NULL, NULL, 0));
}

#ifdef MENIOS_ALLOC_PROFILE
void test_profile_overflow_is_visible_and_does_not_fail_malloc(void) {
  void* pointers[MENIOS_PROFILE_CAPACITY + 8];
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY + 8; i++) {
    pointers[i] = malloc(16);
    TEST_ASSERT_NOT_NULL(pointers[i]);
  }
  menios_alloc_profile_t summary;
  menios_malloc_profile(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(8, summary.dropped_records);
  TEST_ASSERT_EQUAL_UINT(MENIOS_PROFILE_CAPACITY, summary.tracked_live_allocations);
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY + 8; i++) {
    free(pointers[i]);
  }
  menios_malloc_profile(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_allocations);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_bytes);
}
#endif

#define main malloc_stress_main
#include "../app/malloc_stress/malloc_stress.c"
#undef main

void test_malloc_stress_profile_option_runs_and_releases_objects(void) {
  char* args[] = {"malloc_stress", "--iterations=50", "--slots=16", "--max-size=64", "--progress=0", "--profile"};
  TEST_ASSERT_EQUAL_INT(0, malloc_stress_main(6, args));
  menios_alloc_profile_t summary;
  menios_malloc_profile(&summary, NULL, 0);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_allocations);
  TEST_ASSERT_EQUAL_UINT(0, summary.tracked_live_bytes);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_retirement_releases_oldest_arena_and_keeps_live_payload);
  RUN_TEST(test_retirement_unlinks_newest_and_middle_arenas);
  RUN_TEST(test_unmap_failure_keeps_arena_available_for_reuse);
  RUN_TEST(test_repeated_growth_recovers_after_mapping_exhaustion);
  RUN_TEST(test_partially_used_arena_stays_mapped_until_last_free);
  RUN_TEST(test_profile_covers_slab_buddy_direct_and_realloc_requests);
  RUN_TEST(test_malloc_stress_profile_option_runs_and_releases_objects);
#ifdef MENIOS_ALLOC_PROFILE
  RUN_TEST(test_profile_overflow_is_visible_and_does_not_fail_malloc);
#endif
#ifndef MENIOS_DISABLE_SLAB
  RUN_TEST(test_small_allocations_use_dense_slabs_and_release_excess);
  RUN_TEST(test_slab_classes_realloc_and_calloc_preserve_data);
  RUN_TEST(test_slab_invalid_and_duplicate_free_do_not_release_live_neighbor);
#endif
  return UNITY_END();
}
