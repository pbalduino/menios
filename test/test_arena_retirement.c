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
  TEST_ASSERT_EQUAL_UINT64(MAPPING_SIZE, size);
  for(size_t i = 0; i < MAPPING_COUNT; i++) {
    if(addr == mappings[i]) {
      TEST_ASSERT_TRUE(mapped[i]);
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

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_retirement_releases_oldest_arena_and_keeps_live_payload);
  RUN_TEST(test_retirement_unlinks_newest_and_middle_arenas);
  RUN_TEST(test_unmap_failure_keeps_arena_available_for_reuse);
  RUN_TEST(test_repeated_growth_recovers_after_mapping_exhaustion);
  RUN_TEST(test_partially_used_arena_stays_mapped_until_last_free);
  return UNITY_END();
}
