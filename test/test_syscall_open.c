#include "unity.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <sys/fcntl.h>
#include <unistd.h>

#include <kernel/file.h>
#include <kernel/heap.h>
#include <kernel/proc.h>
#include <kernel/syscall.h>
#include <kernel/fs/vfs/vfs.h>

extern proc_info_p current;

typedef struct fake_file_entry_t {
  const char* path;
  const char* contents;
} fake_file_entry_t;

static const fake_file_entry_t fake_files[] = {
  { "/present.txt", "hello" },
  { NULL, NULL }
};

static bool fake_path_matches(const char* candidate, const char* requested) {
  if(candidate == NULL || requested == NULL) {
    return false;
  }
  if(strcmp(candidate, requested) == 0) {
    return true;
  }
  if(candidate[0] == '/' && strcmp(candidate + 1, requested) == 0) {
    return true;
  }
  if(requested[0] == '/' && strcmp(requested + 1, candidate) == 0) {
    return true;
  }
  return false;
}

static unsigned eager_reads;

static bool fake_read_all(void* fs_ctx, const char* path, void** out_buffer, size_t* out_size) {
  (void)fs_ctx;
  eager_reads++;
  if(path == NULL || out_buffer == NULL || out_size == NULL) {
    return false;
  }

  for(size_t idx = 0; fake_files[idx].path != NULL; ++idx) {
    if(fake_path_matches(fake_files[idx].path, path)) {
      size_t len = strlen(fake_files[idx].contents);
      uint8_t* buffer = kmalloc(len);
      if(buffer == NULL) {
        return false;
      }
      memcpy(buffer, fake_files[idx].contents, len);
      *out_buffer = buffer;
      *out_size = len;
      return true;
    }
  }
  return false;
}

static bool fake_list(void* fs_ctx, const char* path, vfs_dir_iter_t iter, void* context) {
  (void)fs_ctx;
  (void)path;
  (void)iter;
  (void)context;
  return false;
}

// File contents are synthesized; even the oversized metadata has no backing allocation.
static size_t reported_size, readable_size, read_chunk;
static unsigned image_reads;

static bool fake_image_stat(void* ctx, const char* path, fs_path_info_t* info) {
  (void)ctx;
  if(!fake_path_matches("/image", path)) { return false; }
  *info = (fs_path_info_t){.size=reported_size, .has_mode=true, .mode=S_IFREG};
  return true;
}

static bool fake_image_read(void* ctx, const char* path, size_t offset, void* buffer,
                            size_t length, size_t* bytes_read) {
  (void)ctx;
  if(!fake_path_matches("/image", path)) { return false; }
  image_reads++;
  size_t available = offset < readable_size ? readable_size - offset : 0;
  size_t n = length < available ? length : available;
  if(n > read_chunk) { n = read_chunk; }
  memset(buffer, 'x', n);
  *bytes_read = n;
  return true;
}

static const vfs_fs_driver_t fake_driver = {
  .list = fake_list,
  .read = fake_image_read,
  .read_all = fake_read_all,
  .write = NULL,
  .write_all = NULL,
  .create_file = NULL,
  .truncate_file = NULL,
  .stat = fake_image_stat,
  .open = NULL,
  .unlink = NULL,
  .mkdir = NULL,
  .rmdir = NULL,
  .rename = NULL,
  .chmod = NULL,
  .utimens = NULL,
  .destroy = NULL,
};

static proc_info_t proc_state;
static cpu_state_t cpu_state;

static unsigned fail_allocation, allocation_attempts;
static int live_allocations;

void* kmalloc(size_t size) {
  if(fail_allocation && ++allocation_attempts == fail_allocation) { return NULL; }
  void* p = malloc(size);
  if(fail_allocation && p) { live_allocations++; }
  return p;
}
void kfree(void* p) {
  if(fail_allocation && p) { live_allocations--; }
  free(p);
}

// Simulate a mapping becoming unavailable at copy time, using ordinary host storage.
static uintptr_t unavailable_byte;
bool proc_user_copy_in(proc_info_p proc, void* dest, virt_addr_t source, size_t length) {
  (void)proc;
  if(unavailable_byte >= source && unavailable_byte - source < length) { return false; }
  memcpy(dest, (const void*)source, length);
  return true;
}

void setUp(void) {
  unavailable_byte = 0;
  memset(&proc_state, 0, sizeof(proc_state));
  proc_file_table_initialize(&proc_state);
  proc_state.cwd[0] = '/';
  proc_state.cwd[1] = '\0';
  proc_state.cwd_len = 1;
  proc_state.user_mode = true;
  proc_state.cpu_state = &cpu_state;
  current = &proc_state;
  vfs_shutdown();
  TEST_ASSERT_TRUE(vfs_mount_root(&fake_driver, NULL, true));
  syscall_initialize();
}

void tearDown(void) {
  proc_file_table_cleanup(&proc_state);
  current = NULL;
  vfs_shutdown();
}

static uint64_t dispatch_syscall(uint64_t number,
                                 uint64_t arg0,
                                 uint64_t arg1,
                                 uint64_t arg2) {
  syscall_frame_t frame = {
    .rax = number,
    .rdi = arg0,
    .rsi = arg1,
    .rdx = arg2,
  };
  syscall_dispatch(&frame);
  return frame.rax;
}

void test_syscall_open_read_close_success(void) {
  const char* path = "/present.txt";
  uint64_t rc = dispatch_syscall(SYS_OPEN, (uint64_t)path, (uint64_t)O_RDONLY, 0);
  TEST_ASSERT_EQUAL_UINT64(0, rc);
  int fd = (int)rc;

  uint8_t buffer[8] = {0};
  syscall_frame_t read_frame = {
    .rax = SYS_READ,
    .rdi = (uint64_t)fd,
    .rsi = (uint64_t)buffer,
    .rdx = sizeof(buffer),
  };
  syscall_dispatch(&read_frame);
  TEST_ASSERT_EQUAL_INT64(5, (int64_t)read_frame.rax);
  TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t*)"hello", buffer, 5);

  syscall_frame_t seek_frame = {
    .rax = SYS_LSEEK,
    .rdi = (uint64_t)fd,
    .rsi = 0,
    .rdx = SEEK_SET,
  };
  syscall_dispatch(&seek_frame);
  TEST_ASSERT_EQUAL_INT64(0, (int64_t)seek_frame.rax);

  uint64_t close_rc = dispatch_syscall(SYS_CLOSE, (uint64_t)fd, 0, 0);
  TEST_ASSERT_EQUAL_UINT64(0, close_rc);
  TEST_ASSERT_NULL(proc_state.files[fd].file);
}

void test_syscall_open_missing_path(void) {
  const char* path = "/missing.txt";
  uint64_t rc = dispatch_syscall(SYS_OPEN, (uint64_t)path, (uint64_t)O_RDONLY, 0);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(-ENOENT), rc);
}

void test_syscall_open_rejects_write_flags(void) {
  const char* path = "/present.txt";
  uint64_t rc = dispatch_syscall(SYS_OPEN, (uint64_t)path, (uint64_t)O_WRONLY, 0);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(-EROFS), rc);
}

static void test_path_length_and_copy_failure_are_distinct(void) {
  char path[256];
  memset(path, 'a', sizeof(path));
  TEST_ASSERT_EQUAL_INT64(-ENAMETOOLONG, dispatch_syscall(SYS_OPEN, (uintptr_t)path, O_RDONLY, 0));
  path[0] = '/';
  path[255] = '\0';
  TEST_ASSERT_EQUAL_INT64(-ENOENT, dispatch_syscall(SYS_OPEN, (uintptr_t)path, O_RDONLY, 0));
  unavailable_byte = (uintptr_t)&path[255];
  TEST_ASSERT_EQUAL_INT64(-EFAULT, dispatch_syscall(SYS_OPEN, (uintptr_t)path, O_RDONLY, 0));
}

static void test_exec_argument_limits_and_copy_failures(void) {
  const char* path = "/missing";
  char word[4097];
  memset(word, 'a', sizeof(word));
  word[4095] = '\0';
  const char* args[66] = {word, NULL};
  TEST_ASSERT_EQUAL_INT64(-ENOENT, dispatch_syscall(SYS_EXECVE, (uintptr_t)path, (uintptr_t)args, 0));
  word[4095] = 'a';
  word[4096] = '\0';
  TEST_ASSERT_EQUAL_INT64(-E2BIG, dispatch_syscall(SYS_EXECVE, (uintptr_t)path, 0, (uintptr_t)args));
  for(size_t i = 0; i < 64; i++) { args[i] = "value"; }
  TEST_ASSERT_EQUAL_INT64(-ENOENT, dispatch_syscall(SYS_EXECVE, (uintptr_t)path, (uintptr_t)args, 0));
  unavailable_byte = (uintptr_t)&args[64];
  TEST_ASSERT_EQUAL_INT64(-EFAULT, dispatch_syscall(SYS_EXECVE, (uintptr_t)path, (uintptr_t)args, 0));
  unavailable_byte = 0;
  args[64] = "";
  TEST_ASSERT_EQUAL_INT64(-E2BIG, dispatch_syscall(SYS_EXECVE, (uintptr_t)path, 0, (uintptr_t)args));
  args[1] = word;
  unavailable_byte = (uintptr_t)word + 2;
  TEST_ASSERT_EQUAL_INT64(-EFAULT, dispatch_syscall(SYS_EXECVE, (uintptr_t)path, (uintptr_t)args, 0));
}

static void test_exec_releases_argument_copies_on_allocation_failure(void) {
  const char* args[] = {"prog", NULL};
  const char* env[] = {"KEY=value", NULL};
  // Each vector needs a pointer table, a scratch buffer and one retained string.
  for(unsigned i = 1; i <= 6; i++) {
    allocation_attempts = 0;
    live_allocations = 0;
    fail_allocation = i;
    int64_t result = dispatch_syscall(SYS_EXECVE, (uintptr_t)"/missing", (uintptr_t)args, (uintptr_t)env);
    fail_allocation = 0;
    TEST_ASSERT_EQUAL_INT64(-ENOMEM, result);
    TEST_ASSERT_EQUAL_INT(0, live_allocations);
  }
}

static void test_exec_checks_size_before_allocating_or_reading_the_image(void) {
  const size_t limit = 32u * 1024u * 1024u;
  reported_size = limit + 1;
  read_chunk = readable_size = reported_size;
  image_reads = eager_reads = 0;
  fail_allocation = 1;
  allocation_attempts = 0;
  int64_t rc = dispatch_syscall(SYS_EXECVE, (uintptr_t)"/image", 0, 0);
  fail_allocation = 0;
  TEST_ASSERT_EQUAL_INT64(-EFBIG, rc);
  TEST_ASSERT_EQUAL_UINT(0, allocation_attempts);
  TEST_ASSERT_EQUAL_UINT(0, image_reads);
  TEST_ASSERT_EQUAL_UINT(0, eager_reads);

  reported_size = readable_size = limit;
  // Reaching the host loader stub confirms the limit is inclusive.
  TEST_ASSERT_EQUAL_INT64(-ENOSYS, dispatch_syscall(SYS_EXECVE, (uintptr_t)"/image", 0, 0));
  TEST_ASSERT_GREATER_THAN_UINT(0, image_reads);
}

static void test_bounded_read_handles_short_reads_and_rejects_changed_size(void) {
  reported_size = readable_size = 7;
  read_chunk = 3;
  void* data = NULL;
  size_t size = 0;
  TEST_ASSERT_EQUAL_INT(0, vfs_read_all_bounded("/image", 8, &data, &size));
  TEST_ASSERT_EQUAL_UINT(7, size);
  TEST_ASSERT_EQUAL_MEMORY("xxxxxxx", data, size);
  kfree(data);

  readable_size = 5;
  TEST_ASSERT_EQUAL_INT(-EIO, vfs_read_all_bounded("/image", 8, &data, &size));
  TEST_ASSERT_NULL(data);
  TEST_ASSERT_EQUAL_UINT(0, size);
  readable_size = 8;
  TEST_ASSERT_EQUAL_INT(-EFBIG, vfs_read_all_bounded("/image", 7, &data, &size));
  TEST_ASSERT_NULL(data);
  TEST_ASSERT_EQUAL_UINT(0, size);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_syscall_open_read_close_success);
  RUN_TEST(test_syscall_open_missing_path);
  RUN_TEST(test_syscall_open_rejects_write_flags);
  RUN_TEST(test_path_length_and_copy_failure_are_distinct);
  RUN_TEST(test_exec_argument_limits_and_copy_failures);
  RUN_TEST(test_exec_releases_argument_copies_on_allocation_failure);
  RUN_TEST(test_exec_checks_size_before_allocating_or_reading_the_image);
  RUN_TEST(test_bounded_read_handles_short_reads_and_rejects_changed_size);
  return UNITY_END();
}
