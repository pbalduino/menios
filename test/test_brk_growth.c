#include "unity.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

enum { MIB = 1024 * 1024, INITIAL = 16 * MIB, CHUNK = 4 * MIB };
static _Alignas(4096) char arena[INITIAL + 2 * CHUNK];
static size_t mapped;
static bool reject_growth;

void* test_arena_map(void* addr, size_t length, int prot, int flags, int fd, off_t offset) {
  TEST_ASSERT_EQUAL_INT(PROT_READ | PROT_WRITE, prot);
  TEST_ASSERT_EQUAL_INT(MAP_PRIVATE | MAP_ANONYMOUS, flags);
  TEST_ASSERT_EQUAL_INT(-1, fd);
  TEST_ASSERT_EQUAL_INT(0, offset);
  if(mapped == 0) {
    TEST_ASSERT_NULL(addr);
    TEST_ASSERT_EQUAL_size_t(INITIAL, length);
  } else {
    TEST_ASSERT_EQUAL_PTR(arena + mapped, addr);
    TEST_ASSERT_EQUAL_size_t(CHUNK, length);
    if(reject_growth) {
      errno = ENOMEM;
      return MAP_FAILED;
    }
  }
  TEST_ASSERT_TRUE(length <= sizeof(arena) - mapped);
  char* start = arena + mapped;
  mapped += length;
  return start;
}

int test_arena_unmap(void* addr, size_t length) {
  (void)addr;
  (void)length;
  TEST_FAIL_MESSAGE("Unexpected unmap");
  return -1;
}

void setUp(void) {}
void tearDown(void) {}

static void test_failed_extension_preserves_break_and_can_be_retried(void) {
  TEST_ASSERT_EQUAL_PTR(arena, sbrk(INITIAL));
  reject_growth = true;
  TEST_ASSERT_EQUAL_PTR((void*)-1, sbrk(CHUNK + 1));
  TEST_ASSERT_EQUAL_INT(ENOMEM, errno);
  TEST_ASSERT_EQUAL_PTR(arena + INITIAL, sbrk(0));

  reject_growth = false;
  TEST_ASSERT_EQUAL_PTR(arena + INITIAL, sbrk(CHUNK + 1));
  TEST_ASSERT_EQUAL_PTR(arena + INITIAL + CHUNK + 1, sbrk(0));
  TEST_ASSERT_EQUAL_size_t(sizeof(arena), mapped);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_failed_extension_preserves_break_and_can_be_retried);
  return UNITY_END();
}
