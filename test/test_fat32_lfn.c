#include "unity.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>

#include <kernel/block_device.h>

#define FAT32_TEST_CLUSTER_COUNT 64u

typedef struct fat32_test_disk_t {
  uint8_t* data;
  size_t   size;
  uint32_t block_size;
  size_t read_calls;
  bool fail_reads;
} fat32_test_disk_t;

static bool test_disk_read(block_device_t* device, uint64_t lba, void* buffer, size_t block_count);
static bool test_disk_write(block_device_t* device, uint64_t lba, const void* buffer, size_t block_count);
static bool test_disk_flush(block_device_t* device);

static const block_device_ops_t test_disk_ops = {
  .read_blocks = test_disk_read,
  .write_blocks = test_disk_write,
  .flush = test_disk_flush,
};

#include "../src/kernel/fs/fat32/fat32.c"

typedef struct fat32_test_env_t {
  fat32_fs_t        fs;
  block_device_t    device;
  fat32_test_disk_t disk;
} fat32_test_env_t;

static bool test_disk_read(block_device_t* device, uint64_t lba, void* buffer, size_t block_count) {
  fat32_test_disk_t* disk = (fat32_test_disk_t*)device->driver_ctx;
  size_t offset = (size_t)lba * disk->block_size;
  size_t bytes = block_count * (size_t)disk->block_size;
  if(offset + bytes > disk->size) {
    TEST_FAIL_MESSAGE("disk read overflow");
    return false;
  }
  disk->read_calls++;
  if(disk->fail_reads) {
    return false;
  }
  memcpy(buffer, disk->data + offset, bytes);
  return true;
}

static bool test_disk_write(block_device_t* device, uint64_t lba, const void* buffer, size_t block_count) {
  fat32_test_disk_t* disk = (fat32_test_disk_t*)device->driver_ctx;
  size_t offset = (size_t)lba * disk->block_size;
  size_t bytes = block_count * (size_t)disk->block_size;
  if(offset + bytes > disk->size) {
    TEST_FAIL_MESSAGE("disk write overflow");
    return false;
  }
  memcpy(disk->data + offset, buffer, bytes);
  return true;
}

static bool test_disk_flush(block_device_t* device) {
  (void)device;
  return true;
}

static void fat32_test_env_init(fat32_test_env_t* env, uint32_t cluster_count) {
  block_cache_initialize();
  memset(env, 0, sizeof(*env));

  env->disk.block_size = 512u;
  env->disk.size = (size_t)env->disk.block_size * (2u + cluster_count);
  env->disk.data = (uint8_t*)malloc(env->disk.size);
  TEST_ASSERT_NOT_NULL(env->disk.data);
  memset(env->disk.data, 0, env->disk.size);

  env->device.block_size = env->disk.block_size;
  env->device.block_count = env->disk.size / env->disk.block_size;
  env->device.driver_ctx = &env->disk;
  env->device.ops = &test_disk_ops;

  fat32_fs_t* fs = &env->fs;
  memset(fs, 0, sizeof(*fs));
  fs->device = &env->device;
  fs->partition_start_lba = 0;
  fs->partition_block_count = env->device.block_count;
  fs->bytes_per_sector = env->disk.block_size;
  fs->sectors_per_cluster = 1u;
  fs->reserved_sectors = 1u;
  fs->num_fats = 1u;
  fs->fat_size_sectors = 1u;
  fs->root_cluster = 2u;
  fs->fat_start_lba = fs->reserved_sectors;
  fs->data_start_lba = fs->fat_start_lba + fs->fat_size_sectors;
  fs->cluster_size_bytes = fs->bytes_per_sector * fs->sectors_per_cluster;
  fs->fat_table_bytes = cluster_count * sizeof(uint32_t);
  fs->max_cluster_index = cluster_count;

  fs->fat_table = kmalloc(fs->fat_table_bytes);
  TEST_ASSERT_NOT_NULL(fs->fat_table);
  memset(fs->fat_table, 0, fs->fat_table_bytes);

  uint32_t* fat = (uint32_t*)fs->fat_table;
  fat[0] = FAT32_EOC_MARK;
  fat[1] = FAT32_EOC_MARK;
  fat[fs->root_cluster] = FAT32_EOC_MARK;
}

static void fat32_test_env_destroy(fat32_test_env_t* env) {
  block_cache_shutdown();
  if(env->fs.fat_table) {
    kfree(env->fs.fat_table);
    env->fs.fat_table = NULL;
  }
  free(env->disk.data);
  env->disk.data = NULL;
}

static void set_short_entry_cluster(fat32_dir_entry_raw_t* entry, uint32_t cluster) {
  entry->first_cluster_low = (uint16_t)(cluster & 0xFFFFu);
  entry->first_cluster_high = (uint16_t)((cluster >> 16) & 0xFFFFu);
}

static void write_directory_entry(fat32_test_env_t* env,
                                  uint32_t parent_cluster,
                                  size_t* next_index,
                                  const char* name,
                                  bool is_directory,
                                  uint32_t* out_directory_cluster) {
  uint8_t sfn[11];
  bool requires_lfn = false;
  TEST_ASSERT_TRUE(fat32_generate_sfn(&env->fs, parent_cluster, name, sfn, &requires_lfn));

  uint16_t units[255];
  size_t name_len;
  TEST_ASSERT_TRUE(fat32_encode_lfn(name, units, &name_len));
  size_t lfn_entries = requires_lfn ? ((name_len + 12u) / 13u) : 0u;
  size_t total_entries = lfn_entries + 1u;

  uint8_t* raw_entries = kmalloc(total_entries * sizeof(fat32_dir_entry_raw_t));
  TEST_ASSERT_NOT_NULL(raw_entries);
  memset(raw_entries, 0, total_entries * sizeof(fat32_dir_entry_raw_t));

  uint32_t new_dir_cluster = 0;
  if(is_directory) {
    new_dir_cluster = fat32_allocate_cluster(&env->fs);
    TEST_ASSERT_NOT_EQUAL(0u, new_dir_cluster);
    TEST_ASSERT_TRUE(fat32_setup_directory_cluster(&env->fs, new_dir_cluster, parent_cluster));
    if(out_directory_cluster) {
      *out_directory_cluster = new_dir_cluster;
    }
  }

  if(lfn_entries > 0) {
    uint8_t checksum = fat32_compute_sfn_checksum(sfn);
    for(size_t i = 0; i < lfn_entries; i++) {
      size_t chunk_index = lfn_entries - 1u - i;
      uint8_t order = (uint8_t)(chunk_index + 1u);
      if(i == 0) {
        order |= 0x40u;
      }
      fat32_lfn_entry_t* lfn_entry =
        (fat32_lfn_entry_t*)(raw_entries + i * sizeof(fat32_dir_entry_raw_t));
      fat32_fill_lfn_entry(lfn_entry, order, checksum, units, name_len, chunk_index);
    }
  }

  fat32_dir_entry_raw_t* short_entry =
    (fat32_dir_entry_raw_t*)(raw_entries + lfn_entries * sizeof(fat32_dir_entry_raw_t));
  memset(short_entry, 0, sizeof(*short_entry));
  memcpy(short_entry->name, sfn, sizeof(short_entry->name));
  short_entry->attr = is_directory ? 0x10u : 0x20u;
  if(is_directory) {
    set_short_entry_cluster(short_entry, new_dir_cluster);
  }
  short_entry->file_size = 0;

  TEST_ASSERT_TRUE(fat32_directory_write_entries(&env->fs,
                                                 parent_cluster,
                                                 (uint32_t)(*next_index),
                                                 raw_entries,
                                                 total_entries,
                                                 true));

  kfree(raw_entries);
  *next_index += total_entries;
  TEST_ASSERT_TRUE(fat32_flush_fat(&env->fs));
}

void setUp(void) {}
void tearDown(void) {}

void test_create_long_filename_file(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "LongFileName123.txt", false, NULL);

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  TEST_ASSERT_EQUAL_HEX8(0x0F, entries[0].attr);
  TEST_ASSERT_EQUAL_HEX8(0x0F, entries[1].attr);
  fat32_dir_entry_raw_t* short_entry = &entries[2];
  TEST_ASSERT_EQUAL_HEX8(0x20, short_entry->attr);
  char decoded[32];
  fat32_decode_sfn(short_entry->name, decoded, sizeof(decoded));
  TEST_ASSERT_EQUAL_STRING("LONGFILE.TXT", decoded);

  char lfn_buffer[256];
  fat32_lfn_chain_t chain = {0};
  fat32_append_lfn_segment(&chain, (const fat32_lfn_entry_t*)&entries[0]);
  fat32_append_lfn_segment(&chain, (const fat32_lfn_entry_t*)&entries[1]);
  TEST_ASSERT_TRUE(fat32_decode_lfn(&chain, entries[2].name, lfn_buffer, sizeof(lfn_buffer)));
  TEST_ASSERT_EQUAL_STRING("LongFileName123.txt", lfn_buffer);

  fat32_test_env_destroy(&env);
}

static void test_unicode_directory_names(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);
  const char *name = "abcdefghijkl🍌-Straße-é";
  fat32_dir_entry_info_t info;
  TEST_ASSERT_TRUE(fat32_create_entry(&env.fs, name, true, false, &info));
  TEST_ASSERT_EQUAL_STRING(name, info.name);
  TEST_ASSERT_TRUE(fat32_find_entry(&env.fs, env.fs.root_cluster,
                                   "ABCDEFGHIJKL🍌-STRASSE-e\xcc\x81", &info, false));
  TEST_ASSERT_FALSE(fat32_create_entry(&env.fs, "ABCDEFGHIJKL🍌-STRASSE-É", true, false, NULL));
  TEST_ASSERT_FALSE(fat32_create_entry(&env.fs, "bad\xc0\x80", true, false, NULL));

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_lfn_entry_t *entries = (fat32_lfn_entry_t *)buffer;
  TEST_ASSERT_EQUAL_HEX16(0xd83c, entries[1].name3[1]);
  TEST_ASSERT_EQUAL_HEX16(0xdf4c, entries[0].name1[0]);
  fat32_dir_entry_raw_t *short_entry = (fat32_dir_entry_raw_t *)&entries[2];
  char alias[40];
  fat32_decode_sfn(short_entry->name, alias, sizeof(alias));
  TEST_ASSERT_TRUE(fat32_find_entry(&env.fs, env.fs.root_cluster, alias, &info, false));
  TEST_ASSERT_EQUAL_STRING(name, info.name);
  fat32_lfn_chain_t chain = {0};
  fat32_append_lfn_segment(&chain, &entries[0]);
  fat32_append_lfn_segment(&chain, &entries[1]);
  char small[8];
  TEST_ASSERT_EQUAL_INT(-1, fat32_decode_lfn(&chain, short_entry->name, small, sizeof(small)));
  entries[0].checksum ^= 1;
  TEST_ASSERT_TRUE(fat32_write_cluster(&env.fs, env.fs.root_cluster, buffer));
  TEST_ASSERT_FALSE(fat32_find_entry(&env.fs, env.fs.root_cluster, name, &info, false));
  entries[0].checksum ^= 1;
  entries[0].name1[0] = 'x';
  TEST_ASSERT_TRUE(fat32_write_cluster(&env.fs, env.fs.root_cluster, buffer));
  TEST_ASSERT_FALSE(fat32_find_entry(&env.fs, env.fs.root_cluster, name, &info, false));
  fat32_test_env_destroy(&env);
}

void test_create_directory_with_long_name(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t root_index = 0;
  uint32_t dir_cluster = 0;
  write_directory_entry(&env, env.fs.root_cluster, &root_index, "Projects Archive", true, &dir_cluster);
  TEST_ASSERT_NOT_EQUAL(0u, dir_cluster);

  uint8_t dir_buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, dir_cluster, dir_buffer));
  const fat32_dir_entry_raw_t* dir_entries = (const fat32_dir_entry_raw_t*)dir_buffer;
  TEST_ASSERT_EQUAL_CHAR('.', (char)dir_entries[0].name[0]);
  TEST_ASSERT_EQUAL_CHAR('.', (char)dir_entries[1].name[0]);
  TEST_ASSERT_EQUAL_CHAR('.', (char)dir_entries[1].name[1]);
  TEST_ASSERT_EQUAL_UINT16(dir_cluster & 0xFFFFu, dir_entries[0].first_cluster_low);
  TEST_ASSERT_EQUAL_UINT16(env.fs.root_cluster & 0xFFFFu, dir_entries[1].first_cluster_low);

  size_t child_index = 0;
  write_directory_entry(&env, dir_cluster, &child_index, "readme.md", false, NULL);

  fat32_test_env_destroy(&env);
}

void test_unique_short_name_generation(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "samplefile.txt", false, NULL);
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "samplefile2.txt", false, NULL);

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;

  const uint8_t expected[11] = { 'S','A','M','P','L','E','~','1','T','X','T' };
  bool found = false;
  for(size_t idx = 0; idx < env.fs.cluster_size_bytes / sizeof(fat32_dir_entry_raw_t); idx++) {
    if(entries[idx].name[0] == 0x00u) {
      break;
    }
    if(entries[idx].attr == 0x0Fu || entries[idx].name[0] == 0xE5u) {
      continue;
    }
    if(memcmp(entries[idx].name, expected, sizeof(expected)) == 0) {
      found = true;
      break;
    }
  }

  TEST_ASSERT_TRUE(found);
  TEST_ASSERT_TRUE(fat32_traverse_path(&env.fs, "/samplefile2.txt", NULL, false));

  fat32_test_env_destroy(&env);
}

void test_remove_file_marks_entries_deleted(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env,
                        env.fs.root_cluster,
                        &next_index,
                        "LongFileName123.txt",
                        false,
                        NULL);

  fat32_dir_entry_info_t info;
  TEST_ASSERT_TRUE(fat32_find_entry(&env.fs, env.fs.root_cluster, "LongFileName123.txt", &info, false));

  int rc = fat32_remove_file_path(&env.fs, "/LongFileName123.txt");
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, rc, "fat32_remove_file_path failed");

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  TEST_ASSERT_EQUAL_UINT8(0xE5u, entries[0].name[0]);
  TEST_ASSERT_EQUAL_UINT8(0xE5u, entries[1].name[0]);
  TEST_ASSERT_EQUAL_UINT8(0xE5u, entries[2].name[0]);

  fat32_test_env_destroy(&env);
}

void test_remove_directory_requires_empty(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t root_index = 0;
  uint32_t projects_cluster = 0;
  write_directory_entry(&env,
                        env.fs.root_cluster,
                        &root_index,
                        "Projects",
                        true,
                        &projects_cluster);

  size_t dir_index = 0;
  write_directory_entry(&env,
                        projects_cluster,
                        &dir_index,
                        "readme.txt",
                        false,
                        NULL);

  fat32_dir_entry_info_t project_info;
  TEST_ASSERT_TRUE(fat32_find_entry(&env.fs, env.fs.root_cluster, "Projects", &project_info, false));
  int rc = fat32_remove_directory_path(&env.fs, "/Projects");
  TEST_ASSERT_EQUAL_INT(-ENOTEMPTY, rc);

  rc = fat32_remove_file_path(&env.fs, "/Projects/readme.txt");
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, rc, "fat32_remove_file_path failed");
  rc = fat32_remove_directory_path(&env.fs, "/Projects");
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, rc, "fat32_remove_directory_path failed");

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;

  size_t expected_deleted = (size_t)project_info.lfn_entries + 1u;
  for(size_t idx = 0; idx < expected_deleted; idx++) {
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0xE5u,
                                    entries[idx].name[0],
                                    "directory entries should be marked deleted");
  }

  fat32_test_env_destroy(&env);
}

void test_fat32_chmod_toggles_read_only(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "LongFileName123.txt", false, NULL);

  fs_mount_t mount = {
    .type = FS_TYPE_FAT32,
    .fat32 = env.fs,
  };

  int rc = fat32_chmod_impl(&mount, "/LongFileName123.txt", 0444);
  TEST_ASSERT_EQUAL_INT(0, rc);

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* short_entry = &entries[2];
  TEST_ASSERT_EQUAL_HEX8(FAT32_ATTR_ARCHIVE | FAT32_ATTR_READ_ONLY, short_entry->attr);

  fs_path_info_t info;
  TEST_ASSERT_TRUE(fs_path_info(&mount, "/LongFileName123.txt", &info));
  TEST_ASSERT_TRUE(info.is_read_only);

  rc = fat32_chmod_impl(&mount, "/LongFileName123.txt", 0644);
  TEST_ASSERT_EQUAL_INT(0, rc);

  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  entries = (fat32_dir_entry_raw_t*)buffer;
  short_entry = &entries[2];
  TEST_ASSERT_EQUAL_HEX8(FAT32_ATTR_ARCHIVE, short_entry->attr);

  TEST_ASSERT_TRUE(fs_path_info(&mount, "/LongFileName123.txt", &info));
  TEST_ASSERT_FALSE(info.is_read_only);

  fat32_test_env_destroy(&env);
}

void test_fat32_fchmod_updates_read_only(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "LongFileName123.txt", false, NULL);

  fs_mount_t mount = {
    .type = FS_TYPE_FAT32,
    .fat32 = env.fs,
  };

  file_t* file = NULL;
  int rc = fat32_open_adapter(&mount, "/LongFileName123.txt", O_RDONLY, 0, &file);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_NOT_NULL(file);

  rc = file_chmod(file, 0444);
  TEST_ASSERT_EQUAL_INT(0, rc);

  file_unref(file);

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* short_entry = &entries[2];
  TEST_ASSERT_EQUAL_HEX8(FAT32_ATTR_ARCHIVE | FAT32_ATTR_READ_ONLY, short_entry->attr);

  fs_path_info_t info;
  TEST_ASSERT_TRUE(fs_path_info(&mount, "/LongFileName123.txt", &info));
  TEST_ASSERT_TRUE(info.is_read_only);

  fat32_test_env_destroy(&env);
}

void test_fat32_futimens_updates_timestamps(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "LongFileName123.txt", false, NULL);

  fs_mount_t mount = {
    .type = FS_TYPE_FAT32,
    .fat32 = env.fs,
  };

  file_t* file = NULL;
  int rc = fat32_open_adapter(&mount, "/LongFileName123.txt", O_RDONLY, 0, &file);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_NOT_NULL(file);

  struct timespec req[2];
  req[0].tv_sec = 1700000500ll;
  req[0].tv_nsec = 0;
  req[1].tv_sec = 1700002000ll;
  req[1].tv_nsec = 0;

  rc = file_utimens(file, req);
  TEST_ASSERT_EQUAL_INT(0, rc);

  file_unref(file);

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* short_entry = &entries[2];

  uint16_t expected_write_date = 0;
  uint16_t expected_write_time = 0;
  uint8_t expected_write_tenths = 0;
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&req[1], &expected_write_date));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_time(&req[1], &expected_write_time, &expected_write_tenths));
  TEST_ASSERT_EQUAL_UINT16(expected_write_date, short_entry->write_date);
  TEST_ASSERT_EQUAL_UINT16(expected_write_time, short_entry->write_time);

  uint16_t expected_access_date = 0;
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&req[0], &expected_access_date));
  TEST_ASSERT_EQUAL_UINT16(expected_access_date, short_entry->last_access_date);

  uint16_t expected_creation_date = 0;
  uint16_t expected_creation_time = 0;
  uint8_t expected_creation_tenths = 0;
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&req[1], &expected_creation_date));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_time(&req[1], &expected_creation_time, &expected_creation_tenths));
  TEST_ASSERT_EQUAL_UINT16(expected_creation_date, short_entry->creation_date);
  TEST_ASSERT_EQUAL_UINT16(expected_creation_time, short_entry->creation_time);
  TEST_ASSERT_EQUAL_UINT8(expected_creation_tenths, short_entry->creation_time_tenths);
  TEST_ASSERT_TRUE((short_entry->attr & FAT32_ATTR_ARCHIVE) != 0);

  fs_path_info_t info;
  TEST_ASSERT_TRUE(fs_path_info(&mount, "/LongFileName123.txt", &info));
  TEST_ASSERT_TRUE(info.has_times);
  TEST_ASSERT_EQUAL_INT64(req[1].tv_sec, info.mtime.tv_sec);
  TEST_ASSERT_EQUAL_INT64(info.mtime.tv_sec, info.ctime.tv_sec);

  time_t expected_atime_sec = (req[0].tv_sec / 86400ll) * 86400ll;
  TEST_ASSERT_EQUAL_INT64(expected_atime_sec, info.atime.tv_sec);

  fat32_test_env_destroy(&env);
}

void test_fat32_utimens_updates_timestamps(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "LongFileName123.txt", false, NULL);

  fs_mount_t mount = {
    .type = FS_TYPE_FAT32,
    .fat32 = env.fs,
  };

  struct timespec req[2];
  req[0].tv_sec = 1700000000ll;
  req[0].tv_nsec = 0;
  req[1].tv_sec = 1700001234ll;
  req[1].tv_nsec = 0;

  int rc = fat32_utimens_path(&mount, "/LongFileName123.txt", req);
  TEST_ASSERT_EQUAL_INT(0, rc);

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* short_entry = &entries[2];

  uint16_t expected_write_date = 0;
  uint16_t expected_write_time = 0;
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&req[1], &expected_write_date));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_time(&req[1], &expected_write_time, NULL));
  TEST_ASSERT_EQUAL_UINT16(expected_write_date, short_entry->write_date);
  TEST_ASSERT_EQUAL_UINT16(expected_write_time, short_entry->write_time);

  uint16_t expected_access_date = 0;
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&req[0], &expected_access_date));
  TEST_ASSERT_EQUAL_UINT16(expected_access_date, short_entry->last_access_date);

  uint16_t expected_creation_date = 0;
  uint16_t expected_creation_time = 0;
  uint8_t expected_creation_tenths = 0;
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&req[1], &expected_creation_date));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_time(&req[1], &expected_creation_time, &expected_creation_tenths));
  TEST_ASSERT_EQUAL_UINT16(expected_creation_date, short_entry->creation_date);
  TEST_ASSERT_EQUAL_UINT16(expected_creation_time, short_entry->creation_time);
  TEST_ASSERT_EQUAL_UINT8(expected_creation_tenths, short_entry->creation_time_tenths);
  TEST_ASSERT_TRUE((short_entry->attr & FAT32_ATTR_ARCHIVE) != 0);

  fs_path_info_t info;
  TEST_ASSERT_TRUE(fs_path_info(&mount, "/LongFileName123.txt", &info));
  TEST_ASSERT_TRUE(info.has_times);
  TEST_ASSERT_EQUAL_INT64(req[1].tv_sec, info.mtime.tv_sec);
  TEST_ASSERT_EQUAL_INT64(info.mtime.tv_sec, info.ctime.tv_sec);

  time_t expected_atime_sec = (req[0].tv_sec / 86400ll) * 86400ll;
  TEST_ASSERT_EQUAL_INT64(expected_atime_sec, info.atime.tv_sec);

  fat32_test_env_destroy(&env);
}

void test_fat32_populate_path_info_rich_metadata(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);

  size_t next_index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, "LongFileName123.txt", false, NULL);

  struct timespec create_ts = { .tv_sec = 1700003001ll, .tv_nsec = 120000000l };
  struct timespec modify_ts = { .tv_sec = 1700004002ll, .tv_nsec = 500000000l };
  struct timespec access_ts = { .tv_sec = 1700005000ll, .tv_nsec = 0 };

  uint8_t buffer[512];
  TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, env.fs.root_cluster, buffer));
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* short_entry = &entries[2];

  short_entry->attr = FAT32_ATTR_READ_ONLY | FAT32_ATTR_HIDDEN | FAT32_ATTR_SYSTEM | FAT32_ATTR_ARCHIVE;
  short_entry->file_size = 1234u;

  uint16_t creation_date = 0;
  uint16_t creation_time = 0;
  uint8_t creation_tenths = 0;
  uint16_t write_date = 0;
  uint16_t write_time = 0;
  uint16_t access_date = 0;

  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&create_ts, &creation_date));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_time(&create_ts, &creation_time, &creation_tenths));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&modify_ts, &write_date));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_time(&modify_ts, &write_time, NULL));
  TEST_ASSERT_TRUE(fat32_timespec_to_fat_date(&access_ts, &access_date));

  short_entry->creation_date = creation_date;
  short_entry->creation_time = creation_time;
  short_entry->creation_time_tenths = creation_tenths;
  short_entry->write_date = write_date;
  short_entry->write_time = write_time;
  short_entry->last_access_date = access_date;

  TEST_ASSERT_TRUE(fat32_write_cluster(&env.fs, env.fs.root_cluster, buffer));

  fat32_dir_entry_info_t info;
  TEST_ASSERT_TRUE(fat32_traverse_path(&env.fs, "/LongFileName123.txt", &info, false));

  fs_path_info_t path_info;
  fat32_populate_path_info(&env.fs, &info, &path_info);

  TEST_ASSERT_TRUE(path_info.has_mode);
  TEST_ASSERT_EQUAL_MESSAGE(S_IFREG | 0444, path_info.mode, "FAT32 mode mismatch");
  TEST_ASSERT_TRUE(path_info.is_read_only);
  TEST_ASSERT_EQUAL_UINT32(1234u, (uint32_t)path_info.size);

  TEST_ASSERT_TRUE(path_info.has_dos_attributes);
  TEST_ASSERT_TRUE(path_info.is_hidden);
  TEST_ASSERT_TRUE(path_info.is_system);
  TEST_ASSERT_TRUE(path_info.is_archived);

  TEST_ASSERT_TRUE(path_info.has_times);
  struct timespec decoded;
  TEST_ASSERT_TRUE(fat32_datetime_to_timespec(write_date, write_time, 0, true, &decoded));
  TEST_ASSERT_EQUAL_INT64(decoded.tv_sec, path_info.mtime.tv_sec);
  TEST_ASSERT_EQUAL_INT(decoded.tv_nsec, path_info.mtime.tv_nsec);
  TEST_ASSERT_TRUE(fat32_datetime_to_timespec(creation_date, creation_time, creation_tenths, true, &decoded));
  TEST_ASSERT_EQUAL_INT64(decoded.tv_sec, path_info.ctime.tv_sec);
  TEST_ASSERT_EQUAL_INT(decoded.tv_nsec, path_info.ctime.tv_nsec);
  TEST_ASSERT_TRUE(fat32_datetime_to_timespec(access_date, 0, 0, false, &decoded));
  TEST_ASSERT_EQUAL_INT64(decoded.tv_sec, path_info.atime.tv_sec);

  fat32_test_env_destroy(&env);
}

static bool assert_listed_long_name(const fs_dir_entry_t* entry, void* context) {
  TEST_ASSERT_EQUAL_STRING((const char*)context, entry->name);
  return true;
}

static void check_lfn_crosses_cluster(size_t start_index, const char* name) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);
  const size_t entries_per_cluster = env.fs.cluster_size_bytes / sizeof(fat32_dir_entry_raw_t);
  uint8_t buffer[512] = {0};
  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  for(size_t i = 0; i < start_index; i++) {
    entries[i].name[0] = 0xE5;
  }
  TEST_ASSERT_TRUE(fat32_write_cluster(&env.fs, env.fs.root_cluster, buffer));
  size_t total_entries = (strlen(name) + 12u) / 13u + 1u;
  size_t cluster_count = (start_index + total_entries + 1u + entries_per_cluster - 1u) / entries_per_cluster;
  uint32_t tail = env.fs.root_cluster;
  for(size_t i = 1; i < cluster_count; i++) {
    uint32_t next = fat32_allocate_cluster(&env.fs);
    TEST_ASSERT_NOT_EQUAL(0, next);
    fat32_set_fat_entry(&env.fs, tail, next);
    tail = next;
  }
  size_t next_index = start_index;
  write_directory_entry(&env, env.fs.root_cluster, &next_index, name, false, NULL);

  fat32_dir_entry_info_t info;
  TEST_ASSERT_TRUE(fat32_find_entry(&env.fs, env.fs.root_cluster, name, &info, false));
  TEST_ASSERT_EQUAL_STRING(name, info.name);
  size_t lfn_count = (strlen(name) + 12u) / 13u;
  TEST_ASSERT_EQUAL_UINT(lfn_count, info.lfn_entries);
  TEST_ASSERT_TRUE(fat32_iterate_directory(&env.fs, env.fs.root_cluster, assert_listed_long_name,
                                          (void*)name, NULL, NULL, false));
  char path[257];
  path[0] = '/';
  strcpy(path + 1, name);
  TEST_ASSERT_EQUAL_INT(0, fat32_remove_file_path(&env.fs, path));
  TEST_ASSERT_FALSE(fat32_find_entry(&env.fs, env.fs.root_cluster, name, &info, false));

  uint32_t cluster = env.fs.root_cluster;
  size_t index = start_index;
  for(size_t i = 0; i <= lfn_count; i++) {
    if(index == entries_per_cluster) {
      cluster = fat32_get_fat_entry(&env.fs, cluster);
      index = 0;
    }
    TEST_ASSERT_TRUE(fat32_read_cluster(&env.fs, cluster, buffer));
    TEST_ASSERT_EQUAL_HEX8(0xE5, entries[index++].name[0]);
  }
  fat32_test_env_destroy(&env);
}

void test_lfn_segments_cross_cluster_boundary(void) {
  check_lfn_crosses_cluster(15, "LongFileName123.txt");
}

void test_lfn_short_entry_starts_next_cluster(void) {
  check_lfn_crosses_cluster(14, "LongFileName123.txt");
}

void test_maximum_lfn_crosses_three_clusters(void) {
  char name[256];
  memset(name, 'x', 255);
  name[255] = '\0';
  check_lfn_crosses_cluster(14, name);
}

static void check_short_name_collisions(unsigned occupied, unsigned hole, const char* expected, size_t max_reads) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);
  uint32_t cluster = env.fs.root_cluster;
  unsigned candidate = 0;
  while(candidate < occupied) {
    uint8_t buffer[512] = {0};
    fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
    for(unsigned slot = 0; slot < 16 && candidate < occupied; slot++, candidate++) {
      char base[9];
      if(candidate == 0) {
        strcpy(base, "SAMPLEFI");
      } else {
        unsigned digits = candidate < 10 ? 1 : (candidate < 100 ? 2 : 3);
        snprintf(base, sizeof(base), "%.*s~%u", (int)(7 - digits), "SAMPLEFILE", candidate);
      }
      memset(entries[slot].name, ' ', 11);
      memcpy(entries[slot].name, base, strlen(base));
      memcpy(entries[slot].name + 8, "TXT", 3);
      entries[slot].attr = 0x20;
      if(candidate == hole) {
        entries[slot].name[0] = 0xE5;
      }
    }
    TEST_ASSERT_TRUE(fat32_write_cluster(&env.fs, cluster, buffer));
    if(candidate < occupied) {
      uint32_t next = fat32_allocate_cluster(&env.fs);
      TEST_ASSERT_NOT_EQUAL(0, next);
      fat32_set_fat_entry(&env.fs, cluster, next);
      cluster = next;
    }
  }
  env.disk.read_calls = 0;
  uint8_t result[11];
  bool lfn = false;
  TEST_ASSERT_TRUE(fat32_generate_sfn(&env.fs, env.fs.root_cluster, "samplefile_extra.txt", result, &lfn));
  TEST_ASSERT_EQUAL_MEMORY(expected, result, 11);
  TEST_ASSERT_TRUE(lfn);
  printf("SFN collision scan: %zu cluster reads for %u occupied aliases\n", env.disk.read_calls, occupied);
  TEST_ASSERT_LESS_OR_EQUAL_size_t(max_reads, env.disk.read_calls);
  fat32_test_env_destroy(&env);
}

void test_short_name_collision_scan_cost(void) {
  check_short_name_collisions(96, 96, "SAMPL~96TXT", 6);
}

void test_short_name_collision_window_rollover(void) {
  check_short_name_collisions(300, 300, "SAMP~300TXT", 38);
}

void test_short_name_collision_reuses_lowest_gap(void) {
  check_short_name_collisions(96, 3, "SAMPLE~3TXT", 6);
}

void test_short_name_with_tilde_does_not_reuse_occupied_alias(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);
  size_t index = 0;
  write_directory_entry(&env, env.fs.root_cluster, &index, "ABCDEF~1.TXT", false, NULL);
  uint8_t result[11];
  TEST_ASSERT_TRUE(fat32_generate_sfn(&env.fs, env.fs.root_cluster, "ABCDEF~1.TXT", result, NULL));
  TEST_ASSERT_EQUAL_MEMORY("ABCDEF~2TXT", result, 11);
  fat32_test_env_destroy(&env);
}

void test_short_name_scan_stops_on_io_error(void) {
  fat32_test_env_t env;
  fat32_test_env_init(&env, FAT32_TEST_CLUSTER_COUNT);
  env.disk.fail_reads = true;
  uint8_t result[11];
  TEST_ASSERT_FALSE(fat32_generate_sfn(&env.fs, env.fs.root_cluster, "samplefile.txt", result, NULL));
  TEST_ASSERT_EQUAL_size_t(1, env.disk.read_calls);
  fat32_test_env_destroy(&env);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_short_name_collision_scan_cost);
  RUN_TEST(test_short_name_collision_window_rollover);
  RUN_TEST(test_short_name_collision_reuses_lowest_gap);
  RUN_TEST(test_short_name_with_tilde_does_not_reuse_occupied_alias);
  RUN_TEST(test_short_name_scan_stops_on_io_error);
  RUN_TEST(test_lfn_segments_cross_cluster_boundary);
  RUN_TEST(test_lfn_short_entry_starts_next_cluster);
  RUN_TEST(test_maximum_lfn_crosses_three_clusters);
  RUN_TEST(test_create_long_filename_file);
  RUN_TEST(test_unicode_directory_names);
  RUN_TEST(test_create_directory_with_long_name);
  RUN_TEST(test_unique_short_name_generation);
  RUN_TEST(test_remove_file_marks_entries_deleted);
  RUN_TEST(test_remove_directory_requires_empty);
  RUN_TEST(test_fat32_chmod_toggles_read_only);
  RUN_TEST(test_fat32_fchmod_updates_read_only);
  RUN_TEST(test_fat32_futimens_updates_timestamps);
  RUN_TEST(test_fat32_populate_path_info_rich_metadata);
  RUN_TEST(test_fat32_utimens_updates_timestamps);
  return UNITY_END();
}
