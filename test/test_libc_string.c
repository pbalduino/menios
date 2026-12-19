#include <stdio.h>
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

void test_memcpy_copies_bytes(void) {
  char src[] = "hello";
  char dest[sizeof(src)];
  memcpy(dest, src, sizeof(src));
  TEST_ASSERT_EQUAL_STRING("hello", dest);
}

void test_memmove_handles_overlap(void) {
  char buffer[8] = "abcdef";
  memmove(buffer + 1, buffer, 5);
  buffer[6] = '\0';
  TEST_ASSERT_EQUAL_STRING("aabcde", buffer);
}

void test_memset_fills_buffer(void) {
  char buffer[5];
  memset(buffer, 'x', 4);
  buffer[4] = '\0';
  TEST_ASSERT_EQUAL_STRING("xxxx", buffer);
}

void test_memcmp_detects_difference(void) {
  const char lhs[] = { 'a', 'b', 'c' };
  const char rhs[] = { 'a', 'b', 'd' };
  TEST_ASSERT_LESS_THAN(0, memcmp(lhs, rhs, sizeof(lhs)));
  TEST_ASSERT_GREATER_THAN(0, memcmp(rhs, lhs, sizeof(lhs)));
  TEST_ASSERT_EQUAL_INT(0, memcmp(lhs, lhs, sizeof(lhs)));
}

void test_memchr_finds_value(void) {
  const char buffer[] = "hello";
  TEST_ASSERT_EQUAL_PTR(&buffer[1], memchr(buffer, 'e', sizeof(buffer)));
  TEST_ASSERT_NULL(memchr(buffer, 'z', sizeof(buffer)));
}

void test_utf8_boundary_encodings(void) {
  static const struct { uint32_t cp; unsigned n; char bytes[4]; } cases[] = {
    {0,1,{0}}, {0x7f,1,"\x7f"}, {0x80,2,"\xc2\x80"}, {0x7ff,2,"\xdf\xbf"},
    {0x800,3,"\xe0\xa0\x80"}, {0xd7ff,3,"\xed\x9f\xbf"}, {0xe000,3,"\xee\x80\x80"},
    {0xffff,3,"\xef\xbf\xbf"}, {0x10000,4,"\xf0\x90\x80\x80"}, {0x10ffff,4,"\xf4\x8f\xbf\xbf"}
  };
  for(size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
    char out[4];
    uint32_t cp;
    size_t used;
    TEST_ASSERT_EQUAL_UINT(cases[i].n, utf8_encode(cases[i].cp, out));
    TEST_ASSERT_EQUAL_MEMORY(cases[i].bytes, out, cases[i].n);
    TEST_ASSERT_EQUAL_INT(0, utf8_decode_n(cases[i].bytes, cases[i].n, &cp, &used));
    TEST_ASSERT_EQUAL_UINT(cases[i].n, used);
    TEST_ASSERT_EQUAL_UINT(cases[i].cp, cp);
    for(unsigned n = 0; n < cases[i].n; ++n) {
      TEST_ASSERT_EQUAL_INT(-2, utf8_decode_n(cases[i].bytes, n, &cp, &used));
      TEST_ASSERT_EQUAL_UINT(0, used);
    }
  }
}

void test_utf8_rejects_invalid_prefixes(void) {
  const char* bad[] = {"\x80", "\xc0", "\xe0\x9f", "\xed\xa0", "\xf0\x8f", "\xf4\x90", "\xff"};
  for(size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
    uint32_t cp;
    size_t used;
    TEST_ASSERT_EQUAL_INT(-1, utf8_decode_n(bad[i], strlen(bad[i]), &cp, &used));
    TEST_ASSERT_FALSE(utf8_validate(bad[i], strlen(bad[i])));
  }
  TEST_ASSERT_TRUE(utf8_validate("a\0€", 5));
  TEST_ASSERT_FALSE(utf8_validate("a\0\xff", 3));
  TEST_ASSERT_EQUAL_UINT(3, utf8_strlen("aé🍌"));
  TEST_ASSERT_TRUE(utf8_strlen("\xc3") == (size_t)-1);
  TEST_ASSERT_EQUAL_UINT(1, strnlen("%*", 1));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_utf8_boundary_encodings);
  RUN_TEST(test_utf8_rejects_invalid_prefixes);
  RUN_TEST(test_memcpy_copies_bytes);
  RUN_TEST(test_memmove_handles_overlap);
  RUN_TEST(test_memset_fills_buffer);
  RUN_TEST(test_memcmp_detects_difference);
  RUN_TEST(test_memchr_finds_value);
  return UNITY_END();
}
