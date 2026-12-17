#include "unity.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/fcntl.h>

#include <kernel/file.h>
#include <kernel/fs/devfs/devfs.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/proc.h>
#include <kernel/syscall.h>

static proc_info_t proc;
static cpu_state_t cpu;
static unsigned root_opens;

static int root_open(void* context, const char* path, int flags, mode_t create_mode, file_t** out_file) {
  (void)context;
  (void)path;
  (void)flags;
  (void)out_file;
  root_opens++;
  return -ENOENT;
}

static const vfs_fs_driver_t root_driver = { .open = root_open };

static int64_t dispatch(uint64_t number, uint64_t arg0, uint64_t arg1, uint64_t arg2) {
  syscall_frame_t frame = { .rax = number, .rdi = arg0, .rsi = arg1, .rdx = arg2 };
  syscall_dispatch(&frame);
  return (int64_t)frame.rax;
}

static int open_device(const char* path, int flags) {
  int fd = (int)dispatch(SYS_OPEN, (uintptr_t)path, flags, 0);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(0, fd);
  return fd;
}

void setUp(void) {
  memset(&proc, 0, sizeof(proc));
  memset(&cpu, 0, sizeof(cpu));
  proc_file_table_initialize(&proc);
  proc.cwd[0] = '/';
  proc.cwd_len = 1;
  proc.user_mode = true;
  proc.cpu_state = &cpu;
  current = &proc;
  root_opens = 0;
  vfs_shutdown();
  TEST_ASSERT_TRUE(devfs_mount());
  // Boot mounts the disk root after /dev; device I/O must still use devfs.
  TEST_ASSERT_TRUE(vfs_mount_root(&root_driver, NULL, false));
  syscall_initialize();
}

void tearDown(void) {
  proc_file_table_cleanup(&proc);
  current = NULL;
  vfs_shutdown();
}

void test_zero_repeated_reads_fill_requested_bytes_without_eof(void) {
  int fd = open_device("/dev/zero", O_RDONLY);
  static unsigned char buffer[65538];
  const size_t sizes[] = { 1, 7, 511, 512, 513, 4096, 16383, 16384, 16385, 65536 };
  for(size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
    for(unsigned repeat = 0; repeat < 10; repeat++) {
      memset(buffer, 0xa5, sizeof(buffer));
      TEST_ASSERT_EQUAL_INT64(sizes[s], dispatch(SYS_READ, fd, (uintptr_t)(buffer + 1), sizes[s]));
      TEST_ASSERT_EQUAL_HEX8(0xa5, buffer[0]);
      TEST_ASSERT_EQUAL_HEX8(0xa5, buffer[sizes[s] + 1]);
      for(size_t i = 1; i <= sizes[s]; i++) {
        TEST_ASSERT_EQUAL_HEX8(0, buffer[i]);
      }
    }
  }
  TEST_ASSERT_EQUAL_UINT(0, root_opens);
}

void test_zero_empty_read_does_not_change_buffer(void) {
  int fd = open_device("/dev/zero", O_RDONLY);
  unsigned char byte = 0xa5;
  TEST_ASSERT_EQUAL_INT64(0, dispatch(SYS_READ, fd, (uintptr_t)&byte, 0));
  TEST_ASSERT_EQUAL_HEX8(0xa5, byte);
  TEST_ASSERT_EQUAL_INT64(1, dispatch(SYS_READ, fd, (uintptr_t)&byte, 1));
  TEST_ASSERT_EQUAL_HEX8(0, byte);
}

void test_null_read_returns_eof(void) {
  int fd = open_device("/dev/null", O_RDONLY);
  unsigned char byte = 0xa5;
  TEST_ASSERT_EQUAL_INT64(0, dispatch(SYS_READ, fd, (uintptr_t)&byte, 1));
  TEST_ASSERT_EQUAL_HEX8(0xa5, byte);
}

void test_null_and_zero_accept_writes_and_readwrite_opens(void) {
  const char* paths[] = { "/dev/null", "/dev/zero" };
  const unsigned char data[] = { 0, 1, 2, 0xff };
  for(size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
    int fd = open_device(paths[i], O_WRONLY);
    TEST_ASSERT_EQUAL_INT64(sizeof(data), dispatch(SYS_WRITE, fd, (uintptr_t)data, sizeof(data)));
    fd = open_device(paths[i], O_RDWR);
    TEST_ASSERT_EQUAL_INT64(sizeof(data), dispatch(SYS_WRITE, fd, (uintptr_t)data, sizeof(data)));
    unsigned char byte = 0xa5;
    TEST_ASSERT_EQUAL_INT64(i == 0 ? 0 : 1, dispatch(SYS_READ, fd, (uintptr_t)&byte, 1));
    TEST_ASSERT_EQUAL_HEX8(i == 0 ? 0xa5 : 0, byte);
  }
}

void test_device_handles_enforce_requested_access(void) {
  const char* paths[] = { "/dev/null", "/dev/zero" };
  unsigned char byte = 0;
  for(size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
    int fd = open_device(paths[i], O_RDONLY);
    TEST_ASSERT_EQUAL_INT64(-EBADF, dispatch(SYS_WRITE, fd, (uintptr_t)&byte, 1));
    fd = open_device(paths[i], O_WRONLY);
    TEST_ASSERT_EQUAL_INT64(-EBADF, dispatch(SYS_READ, fd, (uintptr_t)&byte, 1));
  }
}

void test_tty_handle_keeps_requested_access_mode(void) {
  int fd = open_device("/dev/tty0", O_RDONLY);
  TEST_ASSERT_EQUAL_UINT(FILE_MODE_READ, proc.files[fd].file->mode);
  fd = open_device("/dev/tty0", O_WRONLY);
  TEST_ASSERT_EQUAL_UINT(FILE_MODE_WRITE, proc.files[fd].file->mode);
}

static unsigned session_state[2], session_count;
static int session_close(file_t* file) {
  unsigned* state = file->private_data;
  (*state)++;
  return 0;
}
static const file_ops_t session_ops = {.close = session_close};
static int session_open(char_device_t* device, int flags, file_t** out) {
  (void)device; (void)flags;
  if(session_count == 2) { return -ENFILE; }
  *out = file_create(&session_ops, &session_state[session_count++], FILE_MODE_READ);
  return *out ? 0 : -ENOMEM;
}
static void test_devfs_preserves_per_open_state_and_shared_descriptor_lifetime(void) {
  static char_device_t device = {.name = "session-test", .minor_count = 1,
    .access_mode = FILE_MODE_READ, .open = session_open};
  TEST_ASSERT_EQUAL_INT(0, char_device_register(&device));
  int first = open_device("/dev/session-test", O_RDONLY);
  int second = open_device("/dev/session-test", O_RDONLY);
  TEST_ASSERT_EQUAL_PTR(&session_state[0], proc.files[first].file->private_data);
  TEST_ASSERT_EQUAL_PTR(&session_state[1], proc.files[second].file->private_data);
  int duplicate = proc_file_dup(&proc, first, -1, false);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(0, duplicate);
  TEST_ASSERT_EQUAL_INT(0, proc_file_close(&proc, first));
  TEST_ASSERT_EQUAL_UINT(0, session_state[0]);
  TEST_ASSERT_EQUAL_INT(0, proc_file_close(&proc, duplicate));
  TEST_ASSERT_EQUAL_UINT(1, session_state[0]);
  TEST_ASSERT_EQUAL_UINT(0, session_state[1]);
  TEST_ASSERT_EQUAL_INT(0, proc_file_close(&proc, second));
  TEST_ASSERT_EQUAL_UINT(1, session_state[1]);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_zero_repeated_reads_fill_requested_bytes_without_eof);
  RUN_TEST(test_zero_empty_read_does_not_change_buffer);
  RUN_TEST(test_null_read_returns_eof);
  RUN_TEST(test_null_and_zero_accept_writes_and_readwrite_opens);
  RUN_TEST(test_device_handles_enforce_requested_access);
  RUN_TEST(test_tty_handle_keeps_requested_access_mode);
  RUN_TEST(test_devfs_preserves_per_open_state_and_shared_descriptor_lifetime);
  return UNITY_END();
}
