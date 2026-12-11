#include <unity.h>
#include <errno.h>
#include <stdlib.h>
#include <kernel/heap.h>

#include <kernel/fs/tmpfs/tmpfs.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/file.h>
#include <sys/fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

static bool fail_growth;

void* krealloc(void* ptr, size_t size) {
  if(fail_growth) { return NULL; }
  bool fresh = ptr == NULL;
  void* data = realloc(ptr, size);
  // Known fixture bytes make the gap check independent of host heap contents.
  if(fresh && data) { memset(data, 0x5a, size); }
  return data;
}

void setUp(void) { fail_growth = false; }
void tearDown(void) {}

static void mount_tmpfs(void) {
  TEST_ASSERT_TRUE(vfs_initialize());
  TEST_ASSERT_TRUE(tmpfs_mount());
}

void test_tmpfs_mount_and_roundtrip(void) {
  mount_tmpfs();

  const char *path = "/tmp/testfile";
  const char *message = "hello tmpfs";

  file_t *file = NULL;
  TEST_ASSERT_EQUAL_INT(0, vfs_open(path, O_CREAT | O_RDWR, &file));
  TEST_ASSERT_NOT_NULL(file);

  int64_t written = file_write(file, message, strlen(message));
  TEST_ASSERT_EQUAL_INT((int)strlen(message), (int)written);

  TEST_ASSERT_EQUAL_INT64(0, file_seek(file, 0, SEEK_SET));

  char buffer[32];
  memset(buffer, 0, sizeof(buffer));
  int64_t read = file_read(file, buffer, strlen(message));
  TEST_ASSERT_EQUAL_INT((int)strlen(message), (int)read);
  buffer[read] = '\0';
  TEST_ASSERT_EQUAL_STRING(message, buffer);

  file_unref(file);

  file = NULL;
  TEST_ASSERT_EQUAL_INT(0, vfs_open(path, O_RDONLY, &file));
  TEST_ASSERT_NOT_NULL(file);

  memset(buffer, 0, sizeof(buffer));
  read = file_read(file, buffer, sizeof(buffer) - 1);
  TEST_ASSERT_GREATER_THAN_INT(0, (int)read);
  buffer[read] = '\0';
  TEST_ASSERT_EQUAL_STRING(message, buffer);

  file_unref(file);

  void* snapshot = NULL;
  size_t size = 0;
  TEST_ASSERT_EQUAL_INT(-EFBIG, vfs_read_all_bounded(path, strlen(message) - 1, &snapshot, &size));
  TEST_ASSERT_NULL(snapshot);
  TEST_ASSERT_EQUAL_INT(0, vfs_read_all_bounded(path, strlen(message), &snapshot, &size));
  TEST_ASSERT_EQUAL_UINT(strlen(message), size);
  TEST_ASSERT_EQUAL_MEMORY(message, snapshot, size);
  kfree(snapshot);

  vfs_shutdown();
}

void test_tmpfs_zeroes_gaps_and_preserves_overwrites(void) {
  mount_tmpfs();
  file_t *file = NULL;
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/tmp/gap", O_CREAT | O_RDWR, &file));
  TEST_ASSERT_EQUAL_INT64(1, file_write(file, "a", 1));
  TEST_ASSERT_EQUAL_INT64(8, file_seek(file, 8, SEEK_SET));
  TEST_ASSERT_EQUAL_INT64(0, file_write(file, "", 0));
  TEST_ASSERT_EQUAL_INT64(8, file_seek(file, 0, SEEK_CUR));
  fs_path_info_t info;
  TEST_ASSERT_TRUE(vfs_path_info("/tmp/gap", &info));
  TEST_ASSERT_EQUAL_UINT64(1, info.size);
  TEST_ASSERT_EQUAL_INT64(1, file_write(file, "b", 1));
  TEST_ASSERT_EQUAL_INT64(400, file_seek(file, 400, SEEK_SET));
  TEST_ASSERT_EQUAL_INT64(1, file_write(file, "c", 1));
  TEST_ASSERT_EQUAL_INT64(2, file_seek(file, 2, SEEK_SET));
  TEST_ASSERT_EQUAL_INT64(1, file_write(file, "d", 1));

  char expected[401] = {[0]='a', [2]='d', [8]='b', [400]='c'};
  char result[sizeof(expected)];
  TEST_ASSERT_EQUAL_INT64(0, file_seek(file, 0, SEEK_SET));
  TEST_ASSERT_EQUAL_INT64(sizeof(result), file_read(file, result, sizeof(result)));
  TEST_ASSERT_EQUAL_MEMORY(expected, result, sizeof(result));
  file_unref(file);
  vfs_shutdown();
}

void test_tmpfs_failed_growth_and_empty_append_preserve_file_state(void) {
  mount_tmpfs();
  file_t *file = NULL;
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/tmp/retry", O_CREAT | O_RDWR | O_APPEND, &file));
  TEST_ASSERT_EQUAL_INT64(3, file_write(file, "abc", 3));
  TEST_ASSERT_EQUAL_INT64(20, file_seek(file, 20, SEEK_SET));
  TEST_ASSERT_EQUAL_INT64(0, file_write(file, "", 0));
  TEST_ASSERT_EQUAL_INT64(20, file_seek(file, 0, SEEK_CUR));
  char data[300] = {0};
  fail_growth = true;
  TEST_ASSERT_EQUAL_INT64(-ENOMEM, file_write(file, data, sizeof(data)));
  fail_growth = false;
  TEST_ASSERT_EQUAL_INT64(20, file_seek(file, 0, SEEK_CUR));
  TEST_ASSERT_EQUAL_INT64(-EOVERFLOW, file_seek(file, INT64_MAX, SEEK_END));
  TEST_ASSERT_EQUAL_INT64(-EINVAL, file_seek(file, -21, SEEK_CUR));
  TEST_ASSERT_EQUAL_INT64(20, file_seek(file, 0, SEEK_CUR));
  TEST_ASSERT_EQUAL_INT64(3, file_seek(file, 0, SEEK_END));
  TEST_ASSERT_EQUAL_INT64(1, file_write(file, "d", 1));
  TEST_ASSERT_EQUAL_INT64(0, file_seek(file, 0, SEEK_SET));
  TEST_ASSERT_EQUAL_INT64(4, file_read(file, data, sizeof(data)));
  TEST_ASSERT_EQUAL_MEMORY("abcd", data, 4);
  file_unref(file);
  vfs_shutdown();
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_tmpfs_mount_and_roundtrip);
  RUN_TEST(test_tmpfs_zeroes_gaps_and_preserves_overwrites);
  RUN_TEST(test_tmpfs_failed_growth_and_empty_append_preserve_file_state);
  return UNITY_END();
}
