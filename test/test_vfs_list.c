#include <unity.h>
#include <errno.h>
#include <string.h>
#include <sys/fcntl.h>
#include <kernel/file.h>
#include <kernel/heap.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/fs/tmpfs/tmpfs.h>
#include <kernel/fs/devfs/devfs.h>
#include <kernel/fs/procfs/procfs.h>
#include <kernel/proc.h>
#include <kernel/syscall.h>

static fs_dir_entry_t entries[64];
static size_t count;
static size_t stop_after;
static bool include_shadowed_mount;
static bool fail_listing;
static proc_info_t proc;

static bool collect(const fs_dir_entry_t* entry, void* context) {
  (void)context;
  TEST_ASSERT_LESS_THAN_UINT(64, count);
  entries[count++] = *entry;
  return count < stop_after;
}

static bool fake_list(void* ctx, const char* path, vfs_dir_iter_t iter, void* context) {
  if(fail_listing || (strcmp(path, "/") && strcmp(path, "/sub"))) {
    return false;
  }
  fs_dir_entry_t entry = {0};
  if(ctx != NULL) {
    strcpy(entry.name, ctx);
    if(!iter(&entry, context)) { return true; }
  }
  if(include_shadowed_mount) {
    strcpy(entry.name, "tmp");
    entry.is_directory = false; // The mounted directory must shadow this entry.
    if(!iter(&entry, context)) { return true; }
  }
  return true;
}

static const vfs_fs_driver_t driver = { .list = fake_list };

static size_t occurrences(const char* name) {
  size_t matches = 0;
  for(size_t i = 0; i < count; i++) {
    if(!strcmp(entries[i].name, name)) { matches++; }
  }
  return matches;
}

static void list(const char* path) {
  count = 0;
  TEST_ASSERT_TRUE(vfs_list(path, collect, NULL));
}

void setUp(void) {
  vfs_shutdown();
  memset(&proc, 0, sizeof(proc));
  proc.state = PROC_STATE_RUNNING;
  current = &proc;
  count = 0;
  stop_after = 64;
  include_shadowed_mount = fail_listing = false;
  TEST_ASSERT_TRUE(tmpfs_mount());
  TEST_ASSERT_TRUE(devfs_mount());
  TEST_ASSERT_TRUE(procfs_mount());
  TEST_ASSERT_TRUE(vfs_mount_root(&driver, "root.txt", false));
}

void tearDown(void) {
  vfs_shutdown();
  current = NULL;
}

void test_global_root_lists_direct_mounts(void) {
  list("/");
  TEST_ASSERT_EQUAL_UINT(4, count);
  TEST_ASSERT_EQUAL_UINT(1, occurrences("root.txt"));
  TEST_ASSERT_EQUAL_UINT(1, occurrences("tmp"));
  TEST_ASSERT_EQUAL_UINT(1, occurrences("dev"));
  TEST_ASSERT_EQUAL_UINT(1, occurrences("proc"));
}

void test_tmpfs_root_lists_only_its_files(void) {
  list("/tmp");
  TEST_ASSERT_EQUAL_UINT(0, count);
  file_t* file;
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/tmp/fixture", O_CREAT | O_WRONLY, &file));
  file_unref(file);
  list("/tmp/");
  TEST_ASSERT_EQUAL_UINT(1, count);
  TEST_ASSERT_EQUAL_STRING("fixture", entries[0].name);
}

void test_device_and_proc_roots_do_not_replay_mounts(void) {
  const char* paths[] = { "/dev", "/proc" };
  for(size_t i = 0; i < 2; i++) {
    list(paths[i]);
    TEST_ASSERT_GREATER_THAN_UINT(0, count);
    TEST_ASSERT_EQUAL_UINT(0, occurrences("tmp"));
    TEST_ASSERT_EQUAL_UINT(0, occurrences("dev"));
    TEST_ASSERT_EQUAL_UINT(0, occurrences("proc"));
    TEST_ASSERT_EQUAL_UINT(0, occurrences("root.txt"));
  }
  list("/dev");
  TEST_ASSERT_EQUAL_UINT(1, occurrences("zero"));
}

void test_nested_mounts_appear_only_in_their_parent(void) {
  TEST_ASSERT_TRUE(vfs_mount("/tmp/nested", &driver, "inside.txt", false));
  TEST_ASSERT_TRUE(vfs_mount("/tmp/nested/deep", &driver, "deep.txt", false));
  TEST_ASSERT_TRUE(vfs_mount("/tmp2", &driver, NULL, false));
  list("/tmp//nested/../");
  TEST_ASSERT_EQUAL_UINT(1, count);
  TEST_ASSERT_EQUAL_STRING("nested", entries[0].name);
  TEST_ASSERT_TRUE(entries[0].is_directory);
  list("/tmp/nested");
  TEST_ASSERT_EQUAL_UINT(2, count);
  TEST_ASSERT_EQUAL_UINT(1, occurrences("inside.txt"));
  TEST_ASSERT_EQUAL_UINT(1, occurrences("deep"));
  list("/tmp/nested/deep");
  TEST_ASSERT_EQUAL_UINT(1, count);
  TEST_ASSERT_EQUAL_STRING("deep.txt", entries[0].name);
  list("/");
  TEST_ASSERT_EQUAL_UINT(5, count);
  TEST_ASSERT_EQUAL_UINT(0, occurrences("nested"));
  TEST_ASSERT_EQUAL_UINT(1, occurrences("tmp2"));
}

void test_mounts_under_an_ordinary_subdirectory_are_visible(void) {
  TEST_ASSERT_TRUE(vfs_mount("/sub/child", &driver, NULL, false));
  list("/sub");
  TEST_ASSERT_EQUAL_UINT(2, count);
  TEST_ASSERT_EQUAL_UINT(1, occurrences("child"));
  list("/");
  TEST_ASSERT_EQUAL_UINT(0, occurrences("child"));
}

void test_mount_shadows_same_named_driver_entry_without_duplicates(void) {
  include_shadowed_mount = true;
  list("/");
  TEST_ASSERT_EQUAL_UINT(4, count);
  TEST_ASSERT_EQUAL_UINT(1, occurrences("tmp"));
  for(size_t i = 0; i < count; i++) {
    if(!strcmp(entries[i].name, "tmp")) { TEST_ASSERT_TRUE(entries[i].is_directory); }
  }
}

void test_iterator_stop_prevents_further_driver_and_mount_entries(void) {
  stop_after = 1;
  list("/");
  TEST_ASSERT_EQUAL_UINT(1, count);
  TEST_ASSERT_TRUE(vfs_mount("/empty", &driver, NULL, false));
  TEST_ASSERT_TRUE(vfs_mount("/empty/a", &driver, NULL, false));
  TEST_ASSERT_TRUE(vfs_mount("/empty/b", &driver, NULL, false));
  list("/empty");
  TEST_ASSERT_EQUAL_UINT(1, count);
}

void test_failed_listing_is_not_masked_by_mount_entries(void) {
  fail_listing = true;
  TEST_ASSERT_FALSE(vfs_list("/", collect, NULL));
  TEST_ASSERT_EQUAL_UINT(0, count);
  TEST_ASSERT_FALSE(vfs_list("/", NULL, NULL));
}

void test_listdir_syscall_preserves_mount_scope_and_buffer_bounds(void) {
  syscall_initialize();
  char buffer[4096] = {0};
  syscall_frame_t frame = { .rax = SYS_LISTDIR, .rdi = (uintptr_t)"/tmp",
                            .rsi = (uintptr_t)buffer, .rdx = sizeof(buffer) };
  syscall_dispatch(&frame);
  TEST_ASSERT_EQUAL_INT64(0, frame.rax);
  frame = (syscall_frame_t){ .rax = SYS_LISTDIR, .rdi = (uintptr_t)"/",
                           .rsi = (uintptr_t)(buffer + 1), .rdx = 1 };
  memset(buffer, 0x5a, sizeof(buffer));
  syscall_dispatch(&frame);
  TEST_ASSERT_EQUAL_INT64(-ENOSPC, frame.rax);
  TEST_ASSERT_EQUAL_HEX8(0x5a, buffer[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5a, buffer[2]);
}

static void test_unmount_waits_for_files_children_and_active_lookups(void) {
  file_t* f;
  TEST_ASSERT_EQUAL_INT(0, vfs_open("/tmp/held", O_CREAT | O_RDWR, &f));
  file_ref(f);
  file_unref(f);
  TEST_ASSERT_EQUAL_INT(-EBUSY, vfs_unmount("/tmp"));
  file_unref(f);
  TEST_ASSERT_TRUE(vfs_mount("/tmp/child", &driver, NULL, false));
  TEST_ASSERT_EQUAL_INT(-EBUSY, vfs_unmount("/tmp"));
  TEST_ASSERT_EQUAL_INT(0, vfs_unmount("/tmp/child"));
  char* table;
  size_t len;
  TEST_ASSERT_TRUE(vfs_mount_table(&table, &len));
  TEST_ASSERT_NOT_NULL(strstr(table, "tmpfs /tmp tmpfs rw 0 0\n"));
  TEST_ASSERT_EQUAL_UINT(strlen(table), len);
  kfree(table);
  TEST_ASSERT_EQUAL_INT(0, vfs_unmount("/tmp"));
  TEST_ASSERT_EQUAL_INT(-EINVAL, vfs_unmount("/tmp"));
  TEST_ASSERT_EQUAL_INT(-EBUSY, vfs_unmount("/"));
}

static int unmount_after_retry(void* context) {
  unsigned* attempts = context;
  return ++*attempts == 1 ? -EIO : 0;
}

static void test_unmount_preserves_failed_mount(void) {
  unsigned attempts = 0;
  static const vfs_fs_driver_t retryable = {.name="retry", .unmount=unmount_after_retry};
  TEST_ASSERT_TRUE(vfs_mount("/retry", &retryable, &attempts, false));
  TEST_ASSERT_EQUAL_INT(-EIO, vfs_unmount("/retry"));
  char* table;
  size_t length;
  TEST_ASSERT_TRUE(vfs_mount_table(&table,&length));
  TEST_ASSERT_NOT_NULL(strstr(table, "retry /retry retry rw"));
  kfree(table);
  TEST_ASSERT_EQUAL_INT(0, vfs_unmount("/retry"));
  TEST_ASSERT_EQUAL_UINT(2, attempts);
}

static void test_unicode_path_validation(void) {
  char out[128];
  TEST_ASSERT_FALSE(vfs_build_absolute_path("/", "/bad\xc0\x80/../ok", out, sizeof(out)));
  TEST_ASSERT_EQUAL_INT(-EILSEQ, vfs_walk_path("/", "/bad\xf0\x9f", out, sizeof(out), false));
  TEST_ASSERT_TRUE(vfs_build_absolute_path("/home", "ac\xcc\xa7" "a\xcc\x83o", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/home/ac\xcc\xa7" "a\xcc\x83o", out);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_unicode_path_validation);
  RUN_TEST(test_unmount_preserves_failed_mount);
  RUN_TEST(test_unmount_waits_for_files_children_and_active_lookups);
  RUN_TEST(test_global_root_lists_direct_mounts);
  RUN_TEST(test_tmpfs_root_lists_only_its_files);
  RUN_TEST(test_device_and_proc_roots_do_not_replay_mounts);
  RUN_TEST(test_nested_mounts_appear_only_in_their_parent);
  RUN_TEST(test_mounts_under_an_ordinary_subdirectory_are_visible);
  RUN_TEST(test_mount_shadows_same_named_driver_entry_without_duplicates);
  RUN_TEST(test_iterator_stop_prevents_further_driver_and_mount_entries);
  RUN_TEST(test_failed_listing_is_not_masked_by_mount_entries);
  RUN_TEST(test_listdir_syscall_preserves_mount_scope_and_buffer_bounds);
  return UNITY_END();
}
