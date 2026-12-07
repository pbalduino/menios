#include "unity.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned char input[1537];
static unsigned char output[sizeof(input)];
static size_t input_length;
static size_t input_offset;
static size_t output_length;
static size_t write_limit;
static unsigned read_calls;
static unsigned write_calls;
static unsigned interrupt_read_call;
static unsigned interrupt_write_call;
static int read_error;
static int write_error;
static bool zero_write;
static char diagnostic[256];

static ssize_t cat_read(int fd, void* buffer, size_t length) {
  (void)fd;
  read_calls++;
  if(read_calls == interrupt_read_call || read_error) {
    errno = read_error ? read_error : EINTR;
    return -1;
  }
  size_t count = input_length - input_offset;
  if(count > length) {
    count = length;
  }
  memcpy(buffer, input + input_offset, count);
  input_offset += count;
  return (ssize_t)count;
}

static ssize_t cat_write(int fd, const void* buffer, size_t length) {
  (void)fd;
  write_calls++;
  if(write_calls == interrupt_write_call || write_error) {
    errno = write_error ? write_error : EINTR;
    return -1;
  }
  if(zero_write) {
    return 0;
  }
  size_t count = length < write_limit ? length : write_limit;
  TEST_ASSERT_TRUE(output_length + count <= sizeof(output));
  memcpy(output + output_length, buffer, count);
  output_length += count;
  return (ssize_t)count;
}

static int cat_open(const char* path, int flags, ...) {
  (void)path;
  (void)flags;
  return 3;
}

static int cat_close(int fd) {
  (void)fd;
  return 0;
}

static int cat_fprintf(FILE* stream, const char* format, ...) {
  (void)stream;
  va_list args;
  va_start(args, format);
  int rc = vsnprintf(diagnostic, sizeof(diagnostic), format, args);
  va_end(args);
  return rc;
}

#define main cat_main
#define read cat_read
#define write cat_write
#define open cat_open
#define close cat_close
#define fprintf cat_fprintf
#include "../app/cat/cat.c"
#undef main
#undef read
#undef write
#undef open
#undef close
#undef fprintf

void setUp(void) {
  memset(input, 0, sizeof(input));
  memset(output, 0xa5, sizeof(output));
  input_length = sizeof(input);
  input_offset = output_length = 0;
  write_limit = sizeof(output);
  read_calls = write_calls = 0;
  interrupt_read_call = interrupt_write_call = 0;
  read_error = write_error = 0;
  zero_write = false;
  diagnostic[0] = '\0';
  errno = 0;
}

void tearDown(void) {}

static int run_cat(void) {
  char* argv[] = { "cat", "/dev/zero", NULL };
  return cat_main(2, argv);
}

void test_cat_copies_nul_bytes_across_multiple_reads(void) {
  TEST_ASSERT_EQUAL_INT(0, run_cat());
  TEST_ASSERT_EQUAL_UINT(sizeof(input), output_length);
  TEST_ASSERT_EQUAL_MEMORY(input, output, sizeof(input));
  TEST_ASSERT_EQUAL_STRING("", diagnostic);
}

void test_cat_retries_interruptions_and_partial_writes_without_losing_bytes(void) {
  for(size_t i = 0; i < sizeof(input); i++) {
    input[i] = (unsigned char)i;
  }
  write_limit = 37;
  interrupt_read_call = 2;
  interrupt_write_call = 3;
  TEST_ASSERT_EQUAL_INT(0, run_cat());
  TEST_ASSERT_EQUAL_UINT(sizeof(input), output_length);
  TEST_ASSERT_EQUAL_MEMORY(input, output, sizeof(input));
  TEST_ASSERT_EQUAL_STRING("", diagnostic);
}

void test_cat_reports_read_errors(void) {
  read_error = EIO;
  TEST_ASSERT_EQUAL_INT(1, run_cat());
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, "read error"));
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, "/dev/zero"));
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, strerror(EIO)));
  TEST_ASSERT_EQUAL_UINT(0, write_calls);
}

void test_cat_reports_write_errors(void) {
  write_error = ENOSPC;
  TEST_ASSERT_EQUAL_INT(1, run_cat());
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, "write error"));
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, strerror(ENOSPC)));
  TEST_ASSERT_EQUAL_UINT(1, read_calls);
}

void test_cat_zero_write_fails_without_spinning(void) {
  zero_write = true;
  TEST_ASSERT_EQUAL_INT(1, run_cat());
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, "write error"));
  TEST_ASSERT_NOT_NULL(strstr(diagnostic, strerror(EIO)));
  TEST_ASSERT_EQUAL_UINT(1, write_calls);
}

void test_cat_empty_input_finishes_without_writing(void) {
  input_length = 0;
  TEST_ASSERT_EQUAL_INT(0, run_cat());
  TEST_ASSERT_EQUAL_UINT(0, write_calls);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_cat_copies_nul_bytes_across_multiple_reads);
  RUN_TEST(test_cat_retries_interruptions_and_partial_writes_without_losing_bytes);
  RUN_TEST(test_cat_reports_read_errors);
  RUN_TEST(test_cat_reports_write_errors);
  RUN_TEST(test_cat_zero_write_fails_without_spinning);
  RUN_TEST(test_cat_empty_input_finishes_without_writing);
  return UNITY_END();
}
