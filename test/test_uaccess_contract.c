/* Deterministic host cases for the user-memory primitives in
 * include/kernel/uaccess.h (#507). A small simulated address space gives
 * each arena page a permission; every other address is unmapped. The cases
 * check the window and overflow arithmetic that must reject a span before any
 * page is inspected, and that a rejected transfer copies nothing. */
#include "unity.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <kernel/proc.h>
#include <kernel/uaccess.h>

#define PAGE 4096u
enum { NONE = 0, READ = 1, WRITE = 2 };
static unsigned char arena[4 * PAGE] __attribute__((aligned(PAGE)));
static const int permissions[4] = {READ | WRITE, NONE, READ, READ | WRITE};
static unsigned touches;

/* Overrides the permissive weak stub. */
bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t length, bool write) {
  (void)proc;
  ++touches;
  uintptr_t start = (uintptr_t)arena;
  if(addr < start || length > sizeof(arena) || addr - start > sizeof(arena) - length) { return false; }
  for(uintptr_t page = (addr - start) / PAGE; page <= (addr - start + length - 1) / PAGE; ++page) {
    if(!(permissions[page] & (write ? WRITE : READ))) { return false; }
  }
  return true;
}

static unsigned char* page(unsigned index) { return arena + index * PAGE; }

void setUp(void) {
  memset(arena, 0xa5, sizeof(arena));
  touches = 0;
}
void tearDown(void) {}

struct span { const char* name; uintptr_t base; size_t size; bool write; bool accepted; unsigned touches; };

static void test_span_validation(void) {
  const struct span spans[] = {
    {"zero length, NULL", 0, 0, true, true, 0},
    {"zero length, noncanonical", UINT64_C(0x8000000000000000), 0, true, true, 0},
    {"NULL", 0, 1, false, false, 0},
    {"last user bytes", VM_USER_LIMIT - 8, 8, false, false, 1},
    {"crosses the user limit", VM_USER_LIMIT - 8, 9, false, false, 0},
    {"starts at the user limit", VM_USER_LIMIT, 1, false, false, 0},
    {"noncanonical", UINT64_C(0x8000000000000000), 1, false, false, 0},
    {"kernel half", UINT64_C(0xffffffff80000000), 8, false, false, 0},
    {"wraps", UINTPTR_MAX - 7, 16, false, false, 0},
    {"size exceeds the window", (uintptr_t)page(0), SIZE_MAX, false, false, 0},
    {"writable page", (uintptr_t)page(0), PAGE, true, true, 1},
    {"read-only page, read", (uintptr_t)page(2), 8, false, true, 1},
    {"read-only page, write", (uintptr_t)page(2), 8, true, false, 1},
    {"valid prefix, inaccessible next page", (uintptr_t)page(1) - 4, 8, false, false, 1},
  };
  for(size_t i = 0; i < sizeof(spans) / sizeof(spans[0]); ++i) {
    touches = 0;
    bool accepted = uaccess_check(current, (const void*)spans[i].base, spans[i].size, spans[i].write);
    TEST_ASSERT_EQUAL_MESSAGE(spans[i].accepted, accepted, spans[i].name);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(spans[i].touches, touches, spans[i].name);
  }
  TEST_ASSERT_TRUE(uaccess_check(NULL, NULL, 0, true));
  TEST_ASSERT_FALSE(uaccess_check(NULL, page(0), 1, false));
}

static void test_rejected_transfers_copy_nothing(void) {
  unsigned char out[8];
  memset(out, 0x5a, sizeof(out));
  /* Input that straddles into an inaccessible page leaves the destination. */
  TEST_ASSERT_FALSE(uaccess_read(current, out, page(1) - 4, sizeof(out)));
  TEST_ASSERT_EACH_EQUAL_UINT8(0x5a, out, sizeof(out));
  /* Output is validated in full before the readable prefix is written. */
  TEST_ASSERT_FALSE(uaccess_write(current, page(1) - 4, "12345678", 8));
  TEST_ASSERT_EACH_EQUAL_UINT8(0xa5, page(1) - 4, 4);
  TEST_ASSERT_FALSE(uaccess_write(current, page(2), "12345678", 8));
  TEST_ASSERT_EACH_EQUAL_UINT8(0xa5, page(2), 8);
  TEST_ASSERT_TRUE(uaccess_write(current, page(1) - 8, "12345678", 8));
  TEST_ASSERT_EQUAL_MEMORY("12345678", page(1) - 8, 8);
  /* A missing kernel operand is rejected without touching user memory. */
  touches = 0;
  TEST_ASSERT_FALSE(uaccess_read(current, NULL, page(0), 1));
  TEST_ASSERT_FALSE(uaccess_write(current, page(0), NULL, 1));
  TEST_ASSERT_EQUAL_UINT(0, touches);
}

static void test_strings(void) {
  char out[32];
  /* The terminator in the last readable byte completes the string. */
  memcpy(page(1) - 4, "abc", 4);
  TEST_ASSERT_EQUAL_INT(4, uaccess_string(current, (const char*)page(1) - 4, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("abc", out);
  /* Without it, the next byte is inaccessible. */
  memcpy(page(1) - 4, "abcd", 4);
  TEST_ASSERT_EQUAL_INT(-EFAULT, uaccess_string(current, (const char*)page(1) - 4, out, sizeof(out)));
  TEST_ASSERT_EQUAL_INT(-ENAMETOOLONG, uaccess_string(current, (const char*)page(1) - 4, out, 3));
  TEST_ASSERT_EQUAL_INT(-EFAULT, uaccess_string(current, NULL, out, sizeof(out)));
  TEST_ASSERT_EQUAL_INT(-EFAULT, uaccess_string(current, (const char*)(VM_USER_LIMIT - 1), out, sizeof(out)));
  TEST_ASSERT_EQUAL_INT(-EFAULT, uaccess_string(current, (const char*)(UINTPTR_MAX - 1), out, sizeof(out)));
  /* A read-only string is valid input. */
  memcpy(page(2), "ro", 3);
  TEST_ASSERT_EQUAL_INT(3, uaccess_string(current, (const char*)page(2), out, sizeof(out)));
}

static void test_vectors(void) {
  const char** vector = (const char**)(page(1) - 2 * sizeof(char*));
  vector[0] = "first";
  vector[1] = NULL;
  const char* value = NULL;
  TEST_ASSERT_TRUE(uaccess_pointer_at(current, vector, 0, &value));
  TEST_ASSERT_EQUAL_PTR(vector[0], value);
  TEST_ASSERT_TRUE(uaccess_pointer_at(current, vector, 1, &value));
  TEST_ASSERT_NULL(value);
  /* The next element is on the inaccessible page. */
  TEST_ASSERT_FALSE(uaccess_pointer_at(current, vector, 2, &value));
  /* The element offset would wrap: rejected by arithmetic alone. */
  touches = 0;
  size_t wraps = (UINTPTR_MAX - (uintptr_t)vector) / sizeof(char*) + 1;
  TEST_ASSERT_FALSE(uaccess_pointer_at(current, vector, wraps, &value));
  TEST_ASSERT_FALSE(uaccess_pointer_at(current, (const char* const*)(VM_USER_LIMIT - 4), 0, &value));
  TEST_ASSERT_EQUAL_UINT(0, touches);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_span_validation);
  RUN_TEST(test_rejected_transfers_copy_nothing);
  RUN_TEST(test_strings);
  RUN_TEST(test_vectors);
  return UNITY_END();
}
