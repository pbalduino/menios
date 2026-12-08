#include "unity.h"
#include <string.h>
#include <kernel/heap.h>
#include <kernel/netdev.h>
#include <errno.h>

heap_diagnostics_t heap_get_diagnostics(void) {
  return (heap_diagnostics_t){ .invalid_frees = 7, .last_caller = 0xf00d };
}

int heap_profile_snapshot(menios_alloc_profile_t* summary, menios_alloc_record_t* records, size_t capacity) {
  *summary = (menios_alloc_profile_t){ .enabled = true, .capacity = MENIOS_PROFILE_CAPACITY,
                                     .tracked_live_allocations = 1, .tracked_live_bytes = 16 };
  if(capacity) {
    records[0] = (menios_alloc_record_t){0xbeef, 0xf00d, 16, 1};
    return 1;
  }
  return 0;
}

#include <sys/fcntl.h>
#include <sys/stat.h>

#include <kernel/fs/devfs/devfs.h>
#include <kernel/file.h>
#include <kernel/fs/core.h>
#include <kernel/fs/procfs/procfs.h>
#include <kernel/fs/vfs/vfs.h>

void setUp(void) {
  vfs_shutdown();
}

void tearDown(void) {
  vfs_shutdown();
}

static void assert_directory(const fs_path_info_t* info) {
  TEST_ASSERT_NOT_NULL(info);
  TEST_ASSERT_TRUE(info->is_directory);
  TEST_ASSERT_TRUE(info->has_mode);
  TEST_ASSERT_EQUAL_INT(S_IFDIR, info->mode & S_IFMT);
}

static void assert_regular_file(const fs_path_info_t* info) {
  TEST_ASSERT_NOT_NULL(info);
  TEST_ASSERT_FALSE(info->is_directory);
  TEST_ASSERT_TRUE(info->has_mode);
  TEST_ASSERT_EQUAL_INT(S_IFREG, info->mode & S_IFMT);
}

void test_procfs_stat_reports_entries(void) {
  TEST_ASSERT_TRUE(procfs_mount());

  fs_path_info_t info;
  TEST_ASSERT_TRUE(vfs_path_info("/proc", &info));
  assert_directory(&info);

  TEST_ASSERT_TRUE(vfs_path_info("/proc/meminfo", &info));
  assert_regular_file(&info);
  TEST_ASSERT_TRUE(info.is_read_only);
  TEST_ASSERT_GREATER_THAN_UINT64(0u, info.size);
}

void test_procfs_exposes_heap_diagnostics_and_allocation_origins(void) {
  TEST_ASSERT_TRUE(procfs_mount());
  file_t* file = NULL;
  char buffer[2048] = {0};
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/proc/heapinfo", O_RDONLY, &file));
  TEST_ASSERT_TRUE(file_read(file, buffer, sizeof(buffer) - 1) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buffer, "invalid_frees: 7\n"));
  TEST_ASSERT_NOT_NULL(strstr(buffer, "last_caller: f00d\n"));
  file_unref(file);
  memset(buffer, 0, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/proc/heap_profile", O_RDONLY, &file));
  TEST_ASSERT_TRUE(file_read(file, buffer, sizeof(buffer) - 1) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buffer, "enabled: 1\n"));
  TEST_ASSERT_NOT_NULL(strstr(buffer, "beef f00d 16 1\n"));
  file_unref(file);
}

static int unused_net_transmit(netdev_t* dev, const void* frame, size_t length) {
  (void)dev; (void)frame; (void)length;
  return -EOPNOTSUPP;
}

void test_procfs_reports_network_presence_link_and_counters(void) {
  TEST_ASSERT_TRUE(procfs_mount());
  file_t* file = NULL;
  char buffer[2048] = {0};
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/proc/netdev", O_RDONLY, &file));
  TEST_ASSERT_TRUE(file_read(file, buffer, sizeof(buffer) - 1) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buffer, "interface mac running link"));
  TEST_ASSERT_NULL(strstr(buffer, "eth0"));
  file_unref(file);

  static const netdev_ops_t ops = {.transmit = unused_net_transmit};
  static netdev_t dev = {.ops = &ops, .mac = {2, 0, 0, 0, 0, 1}, .running = true, .link_up = true};
  dev.stats.tx_packets = 7;
  dev.stats.rx_packets = 9;
  TEST_ASSERT_EQUAL_INT(0, netdev_register(&dev));
  memset(buffer, 0, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/proc/netdev", O_RDONLY, &file));
  TEST_ASSERT_TRUE(file_read(file, buffer, sizeof(buffer) - 1) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buffer, "eth0 02:00:00:00:00:01 yes up 7 0 0 0 0 9 "));
  file_unref(file);

  TEST_ASSERT_TRUE(devfs_mount());
  file_t *reader, *writer, *second;
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/dev/eth0", O_RDONLY, &reader));
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/dev/eth0", O_WRONLY, &writer));
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/dev/eth0", O_RDONLY, &second));
  TEST_ASSERT_EQUAL_INT(-EBADF, file_write(reader, buffer, 60));
  TEST_ASSERT_EQUAL_INT(-EBADF, file_read(writer, buffer, 60));
  TEST_ASSERT_EQUAL_INT(-ESPIPE, file_seek(reader, 0, 0));
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, file_write(writer, buffer, 1515));
  TEST_ASSERT_EQUAL_INT(-EOPNOTSUPP, file_write(writer, buffer, 60));
  struct stat st;
  TEST_ASSERT_EQUAL_INT(0, reader->ops->stat(reader, &st));
  TEST_ASSERT_TRUE(S_ISCHR(st.st_mode));
  TEST_ASSERT_EQUAL_UINT(dev.device.dev, st.st_rdev);
  uint64_t flags = netdev_lock(&dev);
  netdev_rx_enqueue_locked(&dev, "abcdefghijklmn", 14);
  netdev_unlock(&dev, flags);
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, file_read(reader, buffer, 13));
  TEST_ASSERT_EQUAL_INT(14, file_read(second, buffer, sizeof(buffer)));
  TEST_ASSERT_EQUAL_MEMORY("abcdefghijklmn", buffer, 14);
  TEST_ASSERT_EQUAL_INT(-EAGAIN, file_read(reader, buffer, sizeof(buffer)));
  file_unref(reader); file_unref(writer); file_unref(second);
  TEST_ASSERT_TRUE(dev.running);

  dev.link_up = false;
  memset(buffer, 0, sizeof(buffer));
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/proc/netdev", O_RDONLY, &file));
  TEST_ASSERT_TRUE(file_read(file, buffer, sizeof(buffer) - 1) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buffer, "yes down"));
  file_unref(file);
}

void test_devfs_stat_reports_char_devices(void) {
  TEST_ASSERT_TRUE(devfs_mount());

  fs_path_info_t info;
  TEST_ASSERT_TRUE(vfs_path_info("/dev", &info));
  assert_directory(&info);

  TEST_ASSERT_TRUE(vfs_path_info("/dev/null", &info));
  TEST_ASSERT_FALSE(info.is_directory);
  TEST_ASSERT_TRUE(info.has_mode);
  TEST_ASSERT_EQUAL_INT(S_IFCHR, info.mode & S_IFMT);

  file_t* file = NULL;
  int rc = vfs_open("/dev/null", O_WRONLY, &file);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_NOT_NULL(file);

  struct stat st;
  TEST_ASSERT_NOT_NULL(file->ops);
  TEST_ASSERT_NOT_NULL(file->ops->stat);
  TEST_ASSERT_EQUAL_INT(0, file->ops->stat(file, &st));
  TEST_ASSERT_TRUE(S_ISCHR(st.st_mode));

  file_unref(file);
}

void test_pipe_stat_reports_fifo(void) {
  file_t* read_end = NULL;
  file_t* write_end = NULL;
  TEST_ASSERT_EQUAL_INT(0, pipe_create(&read_end, &write_end));
  TEST_ASSERT_NOT_NULL(read_end);
  TEST_ASSERT_NOT_NULL(write_end);

  struct stat st;
  TEST_ASSERT_NOT_NULL(read_end->ops);
  TEST_ASSERT_NOT_NULL(read_end->ops->stat);
  TEST_ASSERT_EQUAL_INT(0, read_end->ops->stat(read_end, &st));
  TEST_ASSERT_TRUE(S_ISFIFO(st.st_mode));
  TEST_ASSERT_EQUAL_INT(4096, st.st_blksize);

  TEST_ASSERT_NOT_NULL(write_end->ops);
  TEST_ASSERT_NOT_NULL(write_end->ops->stat);
  TEST_ASSERT_EQUAL_INT(0, write_end->ops->stat(write_end, &st));
  TEST_ASSERT_TRUE(S_ISFIFO(st.st_mode));

  file_unref(read_end);
  file_unref(write_end);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_procfs_stat_reports_entries);
  RUN_TEST(test_procfs_exposes_heap_diagnostics_and_allocation_origins);
  RUN_TEST(test_procfs_reports_network_presence_link_and_counters);
  RUN_TEST(test_devfs_stat_reports_char_devices);
  RUN_TEST(test_pipe_stat_reports_fifo);
  return UNITY_END();
}
