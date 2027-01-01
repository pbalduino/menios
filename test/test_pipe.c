#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include <unity.h>

#include <kernel/file.h>
#include <kernel/proc.h>

static void reset_current(void) {
  current = NULL;
  memset(&kernel_process_info, 0, sizeof(kernel_process_info));
}

/* A user range the simulated address space refuses; empty accepts all. */
static uintptr_t denied_start, denied_end;

bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t length, bool write) {
  (void)proc;
  (void)write;
  return !length || addr + length <= denied_start || addr >= denied_end;
}

void setUp(void) { denied_start = denied_end = 0; }
void tearDown(void) {}

static void enter_user(void) {
  reset_current();
  current = &kernel_process_info;
  current->user_mode = true;
}

void test_pipe_roundtrip(void) {
  file_t* reader = NULL;
  file_t* writer = NULL;
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&reader, &writer));
  TEST_ASSERT_NOT_NULL(reader);
  TEST_ASSERT_NOT_NULL(writer);

  const char message[] = "hello pipe";
  int64_t written = file_write(writer, message, strlen(message));
  TEST_ASSERT_EQUAL_INT((int)strlen(message), (int)written);

  char buffer[32];
  memset(buffer, 0, sizeof(buffer));
  int64_t read = file_read(reader, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT((int)strlen(message), (int)read);
  TEST_ASSERT_EQUAL_STRING(message, buffer);

  /* Closing writer should signal EOF to reader. */
  file_unref(writer);
  writer = NULL;

  memset(buffer, 0, sizeof(buffer));
  read = file_read(reader, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT(0, (int)read);

  file_unref(reader);
}

void test_pipe_write_after_reader_closed_returns_epipe(void) {
  file_t* reader = NULL;
  file_t* writer = NULL;
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&reader, &writer));

  file_unref(reader);
  reader = NULL;

  int64_t rc = file_write(writer, "x", 1);
  TEST_ASSERT_EQUAL_INT(-EPIPE, (int)rc);

  file_unref(writer);
}

void test_pipe_syscall_roundtrip(void) {
  reset_current();
  current = &kernel_process_info;
  proc_file_table_initialize(current);

  int fds[2] = { -1, -1 };
  TEST_ASSERT_EQUAL_INT(0, pipe(fds));
  TEST_ASSERT_GREATER_OR_EQUAL_INT(0, fds[0]);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(0, fds[1]);

  const char message[] = "syscall pipe";
  ssize_t written = write(fds[1], message, strlen(message));
  TEST_ASSERT_EQUAL_INT((int)strlen(message), (int)written);

  char buffer[32];
  memset(buffer, 0, sizeof(buffer));
  ssize_t read_len = read(fds[0], buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT((int)strlen(message), (int)read_len);
  TEST_ASSERT_EQUAL_STRING(message, buffer);

  TEST_ASSERT_EQUAL_INT(0, close(fds[0]));
  TEST_ASSERT_EQUAL_INT(0, close(fds[1]));

  proc_file_table_cleanup(current);
  reset_current();
}

void test_pipe_nonblocking_flags_and_backpressure(void) {
  file_t *reader, *writer;
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&reader, &writer));
  TEST_ASSERT_EQUAL_INT(O_RDONLY, pipe_file_flags(reader, F_GETFL, 0));
  TEST_ASSERT_EQUAL_INT(O_WRONLY, pipe_file_flags(writer, F_GETFL, 0));
  TEST_ASSERT_EQUAL_INT(-EINVAL, pipe_file_flags(reader, F_SETFL, O_APPEND));
  TEST_ASSERT_EQUAL_INT(0, pipe_file_flags(reader, F_SETFL, O_NONBLOCK));
  TEST_ASSERT_EQUAL_INT(0, pipe_file_flags(writer, F_SETFL, O_NONBLOCK));
  char data[8192] = {0};
  TEST_ASSERT_EQUAL_INT(-EAGAIN, file_read(reader, data, 1));
  TEST_ASSERT_EQUAL_INT(4096, file_write(writer, data, sizeof(data)));
  TEST_ASSERT_EQUAL_INT(-EAGAIN, file_write(writer, data, 1));
  TEST_ASSERT_EQUAL_INT(1, file_read(reader, data, 1));
  // A small write must not consume partial capacity and interleave its bytes.
  TEST_ASSERT_EQUAL_INT(-EAGAIN, file_write(writer, data, 2));
  TEST_ASSERT_EQUAL_INT(4095, file_read(reader, data, sizeof(data)));
  TEST_ASSERT_EQUAL_INT(0, pipe_file_flags(reader, F_SETFL, O_RDONLY));
  TEST_ASSERT_EQUAL_INT(O_RDONLY, pipe_file_flags(reader, F_GETFL, 0));
  file_unref(writer);
  TEST_ASSERT_EQUAL_INT(0, file_read(reader, data, 1));
  file_unref(reader);
}

void test_pipe_zero_length_checks_the_descriptor_end(void) {
  file_t *reader, *writer;
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&reader, &writer));
  TEST_ASSERT_EQUAL_INT(-EBADF, file_write(reader, NULL, 0));
  TEST_ASSERT_EQUAL_INT(-EBADF, file_read(writer, NULL, 0));
  TEST_ASSERT_EQUAL_INT(0, file_write(writer, NULL, 0));
  TEST_ASSERT_EQUAL_INT(0, file_read(reader, NULL, 0));
  file_unref(writer);
  file_unref(reader);
}

// A destination that faults after the reader was woken leaves the bytes queued.
void test_pipe_user_read_fault_consumes_nothing(void) {
  file_t *reader, *writer;
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&reader, &writer));
  TEST_ASSERT_EQUAL_INT(8, file_write(writer, "blockedx", 8));
  enter_user();
  char out[16] = {0};
  denied_start = (uintptr_t)out + 4;
  denied_end = (uintptr_t)out + sizeof(out);
  TEST_ASSERT_EQUAL_INT(-EFAULT, file_read(reader, out, 8));
  TEST_ASSERT_EACH_EQUAL_CHAR(0, out, sizeof(out));
  denied_start = denied_end = 0;
  TEST_ASSERT_EQUAL_INT(8, file_read(reader, out, sizeof(out)));
  TEST_ASSERT_EQUAL_MEMORY("blockedx", out, 8);
  reset_current();
  file_unref(writer);
  file_unref(reader);
}

// Only queued bytes are validated, and a wrapped ring is copied in two pieces:
// a fault in the second returns the first and keeps the rest in order.
void test_pipe_user_read_wrapped_ring(void) {
  file_t *reader, *writer;
  static char fill[4096];
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&reader, &writer));
  TEST_ASSERT_EQUAL_INT(4090, file_write(writer, fill, 4090));
  TEST_ASSERT_EQUAL_INT(4090, file_read(reader, fill, 4090));
  TEST_ASSERT_EQUAL_INT(16, file_write(writer, "0123456789abcdef", 16));
  enter_user();
  char out[32] = {0};
  denied_start = (uintptr_t)out + 8;
  denied_end = (uintptr_t)out + sizeof(out);
  TEST_ASSERT_EQUAL_INT(6, file_read(reader, out, 16));
  TEST_ASSERT_EQUAL_MEMORY("012345", out, 6);
  denied_start = denied_end = 0;
  TEST_ASSERT_EQUAL_INT(10, file_read(reader, out, sizeof(out)));
  TEST_ASSERT_EQUAL_MEMORY("6789abcdef", out, 10);
  TEST_ASSERT_EQUAL_INT(1, file_write(writer, "q", 1));
  // One queued byte fits before the denied range, so the read succeeds.
  denied_start = (uintptr_t)out + 1;
  denied_end = (uintptr_t)out + sizeof(out);
  TEST_ASSERT_EQUAL_INT(1, file_read(reader, out, 16));
  TEST_ASSERT_EQUAL_CHAR('q', out[0]);
  reset_current();
  file_unref(writer);
  file_unref(reader);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_pipe_roundtrip);
  RUN_TEST(test_pipe_write_after_reader_closed_returns_epipe);
  RUN_TEST(test_pipe_syscall_roundtrip);
  RUN_TEST(test_pipe_nonblocking_flags_and_backpressure);
  RUN_TEST(test_pipe_zero_length_checks_the_descriptor_end);
  RUN_TEST(test_pipe_user_read_fault_consumes_nothing);
  RUN_TEST(test_pipe_user_read_wrapped_ring);
  return UNITY_END();
}
