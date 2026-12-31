#include <kernel/fs/core.h>

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <menios/unicode.h>
#include <ctype.h>
#include <errno.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <utime.h>

#include <kernel/block_device.h>
#include <kernel/block_cache.h>
#include <kernel/heap.h>
#include <kernel/serial.h>
#include <kernel/file.h>
#include <kernel/file.h>
#include <kernel/tsc.h>

#define FAT32_LOG_PATH_MAX 96

#define FAT32_ATTR_READ_ONLY 0x01u
#define FAT32_ATTR_HIDDEN    0x02u
#define FAT32_ATTR_SYSTEM    0x04u
#define FAT32_ATTR_VOLUME_ID 0x08u
#define FAT32_ATTR_DIRECTORY 0x10u
#define FAT32_ATTR_ARCHIVE   0x20u

static bool fat32_path_is_root(const char* path) {
  if(path == NULL) {
    return false;
  }
  if(path[0] == '\0') {
    return true;
  }
  if(path[0] == '/' && path[1] == '\0') {
    return true;
  }
  return false;
}

int fat32_chmod_impl(void* fs_ctx, const char* path, mode_t mode);
int fat32_utimens_path(void* fs_ctx, const char* path, const struct timespec times[2]);

static int64_t fat32_days_from_civil(int year, unsigned month, unsigned day);
static void fat32_civil_from_days(int64_t z, int* year, unsigned* month, unsigned* day);
static bool fat32_timespec_to_fat_date(const struct timespec* ts, uint16_t* out_date);
static bool fat32_timespec_to_fat_time(const struct timespec* ts,
                                       uint16_t* out_time,
                                       uint8_t* out_tenths);
static struct timespec fat32_now_timespec(void);
static const char* fat32_debug_path(const char* path, char* buffer, size_t buffer_len) {
  static const uintptr_t kernel_floor = 0xffff800000000000ull;
  static const char hex_digits[] = "0123456789abcdef";

  if(buffer == NULL || buffer_len == 0) {
    return "";
  }

  if(path == NULL) {
    static const char null_repr[] = "(null)";
    size_t copy = sizeof(null_repr);
    if(copy > buffer_len) {
      copy = buffer_len;
    }
    memcpy(buffer, null_repr, copy - 1);
    buffer[copy - 1] = '\0';
    return buffer;
  }

  uintptr_t addr = (uintptr_t)path;
  if(addr >= kernel_floor) {
    size_t copy_len = strnlen(path, buffer_len - 1);
    memcpy(buffer, path, copy_len);
    buffer[copy_len] = '\0';
    return buffer;
  }

  size_t pos = 0;
  static const char prefix[] = "(user:0x";
  for(size_t i = 0; i < sizeof(prefix) - 1 && pos < buffer_len - 1; i++) {
    buffer[pos++] = prefix[i];
  }

  bool started = false;
  for(int shift = (int)(sizeof(uintptr_t) * 8) - 4; shift >= 0 && pos < buffer_len - 1; shift -= 4) {
    char digit = hex_digits[(addr >> shift) & 0xF];
    if(!started) {
      if(digit == '0' && shift > 0) {
        continue;
      }
      started = true;
    }
    buffer[pos++] = digit;
  }
  if(!started && pos < buffer_len - 1) {
    buffer[pos++] = '0';
  }
  if(pos < buffer_len - 1) {
    buffer[pos++] = ')';
  }
  buffer[pos < buffer_len ? pos : buffer_len - 1] = '\0';
  return buffer;
}

#define GPT_HEADER_SIGNATURE 0x5452415020494645ull
#define FAT32_EOC_MARK        0x0FFFFFF8u
#define FAT32_BAD_CLUSTER     0x0FFFFFF7u

typedef struct __attribute__((packed)) gpt_header_t {
  uint64_t signature;
  uint32_t revision;
  uint32_t header_size;
  uint32_t header_crc32;
  uint32_t reserved;
  uint64_t current_lba;
  uint64_t backup_lba;
  uint64_t first_usable_lba;
  uint64_t last_usable_lba;
  uint8_t  disk_guid[16];
  uint64_t partition_entries_lba;
  uint32_t number_of_partition_entries;
  uint32_t size_of_partition_entry;
  uint32_t partition_array_crc32;
} gpt_header_t;

typedef struct __attribute__((packed)) gpt_entry_t {
  uint8_t  type_guid[16];
  uint8_t  unique_guid[16];
  uint64_t first_lba;
  uint64_t last_lba;
  uint64_t attributes;
  uint16_t name[36];
} gpt_entry_t;

typedef struct __attribute__((packed)) fat32_bpb_t {
  uint8_t  jmp_boot[3];
  char     oem_name[8];
  uint16_t bytes_per_sector;
  uint8_t  sectors_per_cluster;
  uint16_t reserved_sector_count;
  uint8_t  num_fats;
  uint16_t root_entry_count;
  uint16_t total_sectors_16;
  uint8_t  media;
  uint16_t fat_size_16;
  uint16_t sectors_per_track;
  uint16_t num_heads;
  uint32_t hidden_sectors;
  uint32_t total_sectors_32;
  uint32_t fat_size_32;
  uint16_t ext_flags;
  uint16_t fs_version;
  uint32_t root_cluster;
  uint16_t fs_info_sector;
  uint16_t backup_boot_sector;
  uint8_t  reserved[12];
  uint8_t  drive_number;
  uint8_t  reserved1;
  uint8_t  boot_signature;
  uint32_t volume_id;
  char     volume_label[11];
  char     fs_type[8];
} fat32_bpb_t;

typedef struct __attribute__((packed)) fat32_dir_entry_raw_t {
  uint8_t  name[11];
  uint8_t  attr;
  uint8_t  nt_reserved;
  uint8_t  creation_time_tenths;
  uint16_t creation_time;
  uint16_t creation_date;
  uint16_t last_access_date;
  uint16_t first_cluster_high;
  uint16_t write_time;
  uint16_t write_date;
  uint16_t first_cluster_low;
  uint32_t file_size;
} fat32_dir_entry_raw_t;

typedef struct __attribute__((packed)) fat32_lfn_entry_t {
  uint8_t  order;
  uint16_t name1[5];
  uint8_t  attr;
  uint8_t  type;
  uint8_t  checksum;
  uint16_t name2[6];
  uint16_t first_cluster_low;
  uint16_t name3[2];
} fat32_lfn_entry_t;

typedef struct fat32_fs_t {
  block_device_t* device;
  uint64_t        partition_start_lba;
  uint64_t        partition_block_count;
  uint32_t        bytes_per_sector;
  uint32_t        sectors_per_cluster;
  uint32_t        reserved_sectors;
  uint32_t        num_fats;
  uint32_t        fat_size_sectors;
  uint32_t        root_cluster;
  uint64_t        fat_start_lba;
  uint64_t        data_start_lba;
  uint32_t        cluster_size_bytes;
  uint32_t        max_cluster_index;
  uint8_t*        fat_table;
  size_t          fat_table_bytes;
} fat32_fs_t;

struct fs_mount_t {
  fs_type_t type;
  fat32_fs_t fat32;
};

static inline char fat32_upcase(char ch) {
  if(ch >= 'a' && ch <= 'z') {
    return (char)(ch - 'a' + 'A');
  }
  return ch;
}

/* Return a comparison status separately so a failed normalization can never
 * authorize creating a second, equivalent directory entry. */
static int fat32_name_compare(const char *a, const char *b, int *order) {
  const unsigned char *x = (const unsigned char *)a;
  const unsigned char *y = (const unsigned char *)b;
  for(; *x && *x < 128; ++x) {}
  for(; *y && *y < 128; ++y) {}
  if(*x || *y) return unicode_compare(a, b, true, order);
  while(*a && fat32_upcase(*a) == fat32_upcase(*b)) { ++a; ++b; }
  *order = fat32_upcase(*a) - fat32_upcase(*b);
  return 0;
}

static bool gpt_read_header(block_device_t* device, gpt_header_t* header, uint8_t* buffer) {
  if(!block_device_read(device, 1, buffer, 1)) {
    return false;
  }

  memcpy(header, buffer, sizeof(gpt_header_t));
  if(header->signature != GPT_HEADER_SIGNATURE) {
    return false;
  }

  if(header->header_size < sizeof(gpt_header_t)) {
    return false;
  }

  if(header->size_of_partition_entry == 0 || header->size_of_partition_entry > device->block_size) {
    return false;
  }

  return true;
}

static bool gpt_read_entry(block_device_t* device,
                           const gpt_header_t* header,
                           uint32_t index,
                           uint8_t* buffer,
                           gpt_entry_t* entry) {
  if(index >= header->number_of_partition_entries) {
    return false;
  }

  uint32_t entries_per_block = device->block_size / header->size_of_partition_entry;
  if(entries_per_block == 0) {
    return false;
  }

  uint64_t block_index = index / entries_per_block;
  uint64_t entry_lba = header->partition_entries_lba + block_index;
  uint32_t offset_in_block = index % entries_per_block;

  if(!block_device_read(device, entry_lba, buffer, 1)) {
    return false;
  }

  const uint8_t* src = buffer + (offset_in_block * header->size_of_partition_entry);
  memset(entry, 0, sizeof(gpt_entry_t));
  size_t copy_bytes = header->size_of_partition_entry < sizeof(gpt_entry_t)
                        ? header->size_of_partition_entry
                        : sizeof(gpt_entry_t);
  memcpy(entry, src, copy_bytes);
  return true;
}

static bool fat32_is_guid_zero(const uint8_t guid[16]) {
  for(size_t i = 0; i < 16; i++) {
    if(guid[i] != 0) {
      return false;
    }
  }
  return true;
}

static bool fat32_load_fat_table(fat32_fs_t* fs) {
  fs->fat_table_bytes = (size_t)fs->fat_size_sectors * fs->bytes_per_sector;
  fs->fat_table = kmalloc(fs->fat_table_bytes);
  if(fs->fat_table == NULL) {
    return false;
  }

  if(!block_device_read(fs->device, fs->fat_start_lba, fs->fat_table, fs->fat_size_sectors)) {
    kfree(fs->fat_table);
    fs->fat_table = NULL;
    fs->fat_table_bytes = 0;
    return false;
  }

  fs->max_cluster_index = (uint32_t)(fs->fat_table_bytes / sizeof(uint32_t));
  return true;
}

static bool fat32_validate_bpb(const fat32_bpb_t* bpb, block_device_t* device) {
  if(bpb->bytes_per_sector == 0 || bpb->sectors_per_cluster == 0) {
    return false;
  }

  if(bpb->bytes_per_sector != device->block_size) {
    return false;
  }

  if(bpb->num_fats == 0 || bpb->fat_size_32 == 0) {
    return false;
  }

  uint32_t total_sectors = bpb->total_sectors_32;
  if(total_sectors == 0) {
    total_sectors = bpb->total_sectors_16;
  }

  if(total_sectors == 0) {
    return false;
  }

  uint32_t data_sectors = total_sectors - (bpb->reserved_sector_count + (uint32_t)bpb->num_fats * bpb->fat_size_32);
  if(data_sectors == 0) {
    return false;
  }

  uint32_t total_clusters = data_sectors / bpb->sectors_per_cluster;
  if(total_clusters < 65525u) {
    return false;
  }

  return true;
}

static bool fat32_mount_from_partition(block_device_t* device,
                                       const gpt_entry_t* partition,
                                       uint8_t* sector_buffer,
                                       fs_mount_t** out_mount) {
  if(out_mount == NULL) {
    return false;
  }

  if((!partition->first_lba && !device->parent) || partition->last_lba >= device->block_count ||
     partition->last_lba <= partition->first_lba) {
    return false;
  }

  uint64_t partition_blocks = (partition->last_lba - partition->first_lba) + 1u;

  if(!block_device_read(device, partition->first_lba, sector_buffer, 1)) {
    return false;
  }

  if(sector_buffer[510] != 0x55 || sector_buffer[511] != 0xAA) {
    return false;
  }

  const fat32_bpb_t* bpb = (const fat32_bpb_t*)sector_buffer;
  if(!fat32_validate_bpb(bpb, device)) {
    return false;
  }

  fs_mount_t* mount = kmalloc(sizeof(fs_mount_t));
  if(mount == NULL) {
    return false;
  }
  memset(mount, 0, sizeof(fs_mount_t));

  mount->type = FS_TYPE_FAT32;
  fat32_fs_t* fs = &mount->fat32;
  fs->device = device;
  fs->partition_start_lba = partition->first_lba;
  fs->partition_block_count = partition_blocks;
  fs->bytes_per_sector = bpb->bytes_per_sector;
  fs->sectors_per_cluster = bpb->sectors_per_cluster;
  fs->reserved_sectors = bpb->reserved_sector_count;
  fs->num_fats = bpb->num_fats;
  fs->fat_size_sectors = bpb->fat_size_32;
  fs->root_cluster = bpb->root_cluster;
  fs->cluster_size_bytes = fs->bytes_per_sector * fs->sectors_per_cluster;
  fs->fat_start_lba = fs->partition_start_lba + fs->reserved_sectors;
  fs->data_start_lba = fs->fat_start_lba + (uint64_t)fs->num_fats * fs->fat_size_sectors;

  if(!fat32_load_fat_table(fs)) {
    kfree(mount);
    return false;
  }

  block_device_get(device);
  *out_mount = mount;
  serial_printf("fat32: mounted partition LBA %llu size %llu blocks\n",
                (unsigned long long)partition->first_lba,
                (unsigned long long)partition_blocks);
  return true;
}

static uint32_t fat32_get_fat_entry(const fat32_fs_t* fs, uint32_t cluster) {
  if(cluster >= fs->max_cluster_index) {
    return FAT32_BAD_CLUSTER;
  }
  const uint32_t* fat = (const uint32_t*)fs->fat_table;
  return fat[cluster] & 0x0FFFFFFFu;
}

static void fat32_set_fat_entry(fat32_fs_t* fs, uint32_t cluster, uint32_t value) {
  if(cluster >= fs->max_cluster_index) {
    return;
  }
  uint32_t* fat = (uint32_t*)fs->fat_table;
  fat[cluster] = value & 0x0FFFFFFFu;
}

static uint32_t fat32_allocate_cluster(fat32_fs_t* fs) {
  if(fs->fat_table == NULL) {
    return 0;
  }

  uint32_t* fat = (uint32_t*)fs->fat_table;
  for(uint32_t cluster = 2u; cluster < fs->max_cluster_index; cluster++) {
    if((fat[cluster] & 0x0FFFFFFFu) == 0) {
      fat[cluster] = FAT32_EOC_MARK;
      return cluster;
    }
  }
  return 0;
}

static void fat32_free_cluster_chain(fat32_fs_t* fs, uint32_t start_cluster) {
  uint32_t cluster = start_cluster;
  while(cluster >= 2u && cluster < fs->max_cluster_index) {
    uint32_t next = fat32_get_fat_entry(fs, cluster);
    fat32_set_fat_entry(fs, cluster, 0);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
  }
}

static bool fat32_flush_fat(fat32_fs_t* fs) {
  if(fs->fat_table == NULL) {
    return false;
  }

  for(uint32_t fat_index = 0; fat_index < fs->num_fats; fat_index++) {
    uint64_t lba = fs->fat_start_lba + (uint64_t)fat_index * fs->fat_size_sectors;
    if(!block_device_write(fs->device, lba, fs->fat_table, fs->fat_size_sectors)) {
      return false;
    }
  }
  return true;
}

static bool fat32_read_cluster(const fat32_fs_t* fs, uint32_t cluster, void* buffer) {
  if(cluster < 2u) {
    return false;
  }

  block_device_t* device = fs->device;
  if(device == NULL || device->block_size == 0) {
    return false;
  }

  uint64_t lba = fs->data_start_lba + (uint64_t)(cluster - 2u) * fs->sectors_per_cluster;
  uint8_t* out = (uint8_t*)buffer;
  size_t sector_size = device->block_size;

  for(uint32_t i = 0; i < fs->sectors_per_cluster; i++) {
    buffer_head_t* bh = bread(device, lba + i);
    if(bh == NULL) {
      return false;
    }
    memcpy(out + i * sector_size, bh->data, sector_size);
    brelse(bh);
  }

  return true;
}

static bool fat32_write_cluster(const fat32_fs_t* fs, uint32_t cluster, const void* buffer) {
  if(cluster < 2u) {
    return false;
  }

  block_device_t* device = fs->device;
  if(device == NULL || device->block_size == 0) {
    return false;
  }

  uint64_t lba = fs->data_start_lba + (uint64_t)(cluster - 2u) * fs->sectors_per_cluster;
  const uint8_t* src = (const uint8_t*)buffer;
  size_t sector_size = device->block_size;

  for(uint32_t i = 0; i < fs->sectors_per_cluster; i++) {
    buffer_head_t* bh = bget(device, lba + i);
    if(bh == NULL) {
      return false;
    }
    memcpy(bh->data, src + i * sector_size, sector_size);
    bh->block_size = sector_size;
    bh->valid = true;
    bdirty(bh);
    if(!bwrite(bh)) {
      brelse(bh);
      return false;
    }
    brelse(bh);
  }

  return true;
}

static bool fat32_zero_cluster(const fat32_fs_t* fs, uint32_t cluster) {
  if(cluster < 2u) {
    return false;
  }

  block_device_t* device = fs->device;
  if(device == NULL || device->block_size == 0) {
    return false;
  }

  uint64_t lba = fs->data_start_lba + (uint64_t)(cluster - 2u) * fs->sectors_per_cluster;
  size_t sector_size = device->block_size;

  for(uint32_t i = 0; i < fs->sectors_per_cluster; i++) {
    buffer_head_t* bh = bget(device, lba + i);
    if(bh == NULL) {
      return false;
    }
    memset(bh->data, 0, sector_size);
    bh->block_size = sector_size;
    bh->valid = true;
    bdirty(bh);
    if(!bwrite(bh)) {
      brelse(bh);
      return false;
    }
    brelse(bh);
  }

  return true;
}

static size_t fat32_count_clusters(const fat32_fs_t* fs,
                                   uint32_t first_cluster,
                                   uint32_t* last_cluster_out) {
  size_t count = 0;
  uint32_t cluster = first_cluster;
  uint32_t last = 0;
  while(cluster >= 2u && cluster < fs->max_cluster_index) {
    last = cluster;
    count++;
    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
  }
  if(last_cluster_out != NULL) {
    *last_cluster_out = (count == 0) ? 0 : last;
  }
  return count;
}

static bool fat32_directory_append_cluster(fat32_fs_t* fs,
                                           uint32_t dir_cluster,
                                           uint32_t* new_cluster_out) {
  uint32_t last = dir_cluster;
  while(true) {
    uint32_t next = fat32_get_fat_entry(fs, last);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    last = next;
  }

  uint32_t new_cluster = fat32_allocate_cluster(fs);
  if(new_cluster == 0) {
    return false;
  }

  fat32_set_fat_entry(fs, last, new_cluster);
  fat32_set_fat_entry(fs, new_cluster, FAT32_EOC_MARK);
  if(!fat32_zero_cluster(fs, new_cluster)) {
    fat32_set_fat_entry(fs, last, FAT32_EOC_MARK);
    fat32_set_fat_entry(fs, new_cluster, 0);
    return false;
  }

  if(new_cluster_out) {
    *new_cluster_out = new_cluster;
  }
  return true;
}

static bool fat32_directory_find_free_entries(fat32_fs_t* fs,
                                              uint32_t start_cluster,
                                              uint32_t required_entries,
                                              uint32_t* out_cluster,
                                              uint32_t* out_index,
                                              bool* used_end_marker) {
  if(out_cluster == NULL || out_index == NULL) {
    return false;
  }

  if(required_entries == 0) {
    required_entries = 1;
  }

  size_t entries_per_cluster = fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t);
  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  serial_printf("fat32_directory_find_free_entries: start_cluster=%u required=%u\n",
                start_cluster,
                required_entries);

  uint32_t cluster = start_cluster;
  uint32_t run_start_cluster = 0;
  uint32_t run_start_index = 0;
  size_t run_length = 0;
  bool run_used_end = false;

  while(cluster >= 2u && cluster < fs->max_cluster_index) {
    if(!fat32_read_cluster(fs, cluster, buffer)) {
      kfree(buffer);
      return false;
    }

    fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
    for(size_t idx = 0; idx < entries_per_cluster; idx++) {
      uint8_t first = entries[idx].name[0];
      bool free_entry = (first == 0xE5u) || (first == 0x00u);
      if(free_entry) {
        if(run_length == 0) {
          run_start_cluster = cluster;
          run_start_index = (uint32_t)idx;
          run_used_end = (first == 0x00u);
        } else if(first == 0x00u) {
          run_used_end = true;
        }

        run_length++;

        if(run_length >= required_entries) {
          serial_printf("fat32_directory_find_free_entries: found cluster=%u index=%u length=%zu used_end=%s\n",
                        run_start_cluster,
                        run_start_index,
                        run_length,
                        run_used_end ? "yes" : "no");
          *out_cluster = run_start_cluster;
          *out_index = run_start_index;
          if(used_end_marker) {
            *used_end_marker = run_used_end;
          }
          kfree(buffer);
          return true;
        }

        if(first == 0x00u) {
          size_t remaining_in_cluster = entries_per_cluster - idx - 1;
          if(run_length + remaining_in_cluster >= required_entries) {
            *out_cluster = run_start_cluster;
            *out_index = run_start_index;
            if(used_end_marker) {
              *used_end_marker = true;
            }
            kfree(buffer);
            return true;
          }
          // Need more entries beyond this cluster.
          kfree(buffer);
          goto append_clusters;
        }
      } else {
        run_length = 0;
        run_used_end = false;
      }
    }

    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
  }

  kfree(buffer);

append_clusters:
  {
    uint32_t start_cluster_for_allocation = start_cluster;

    size_t remaining_needed = (run_length >= required_entries) ? 0
                               : (required_entries - run_length);
    size_t clusters_needed = (remaining_needed + entries_per_cluster - 1u) / entries_per_cluster;
    if(run_length == 0 && clusters_needed == 0) {
      clusters_needed = (required_entries + entries_per_cluster - 1u) / entries_per_cluster;
    }

    uint32_t first_new_cluster = 0;
    for(size_t i = 0; i < clusters_needed; i++) {
      uint32_t new_cluster = 0;
      if(!fat32_directory_append_cluster(fs, start_cluster_for_allocation, &new_cluster)) {
        return false;
      }
      if(first_new_cluster == 0) {
        first_new_cluster = new_cluster;
      }
    }

    if(run_length > 0) {
      *out_cluster = run_start_cluster;
      *out_index = run_start_index;
      if(used_end_marker) {
        *used_end_marker = run_used_end || clusters_needed > 0;
      }
      return true;
    }

    if(first_new_cluster == 0) {
      if(!fat32_directory_append_cluster(fs, start_cluster_for_allocation, &first_new_cluster)) {
        return false;
      }
    }

    *out_cluster = first_new_cluster;
    *out_index = 0;
    if(used_end_marker) {
      *used_end_marker = true;
    }
    return true;
  }
}

static const char* fat32_strrchr(const char* str, char ch) {
  const char* last = NULL;
  while(str && *str) {
    if(*str == ch) {
      last = str;
    }
    str++;
  }
  return last;
}

static bool fat32_split_path(const char* path,
                             char* parent,
                             size_t parent_capacity,
                             char* name,
                             size_t name_capacity) {
  if(path == NULL || parent == NULL || name == NULL) {
    return false;
  }

  // A root path needs room for the slash, a 255-byte name, and the terminator.
  char relative[257];
  size_t path_len = strlen(path);
  if(path_len == 0) {
    return false;
  }

  if(path[0] != '/') {
    if(path_len + 2u > sizeof(relative)) {
      return false;
    }
    relative[0] = '/';
    strcpy(relative + 1, path);
  } else {
    if(path_len + 1u > sizeof(relative)) {
      return false;
    }
    strcpy(relative, path);
  }

  const char* last_slash = fat32_strrchr(relative, '/');
  if(last_slash == NULL) {
    return false;
  }

  size_t parent_len = (size_t)(last_slash - relative);
  if(parent_len == 0) {
    if(parent_capacity < 2u) {
      return false;
    }
    strcpy(parent, "/");
  } else {
    if(parent_len + 1u > parent_capacity) {
      return false;
    }
    memcpy(parent, relative, parent_len);
    parent[parent_len] = '\0';
  }

  const char* child = last_slash + 1;
  if(*child == '\0') {
    return false;
  }
  size_t child_len = strlen(child);
  if(child_len + 1u > name_capacity) {
    return false;
  }
  strcpy(name, child);
  return true;
}

static bool fat32_is_valid_sfn_char(char ch) {
  if(ch >= 'A' && ch <= 'Z') {
    return true;
  }
  if(ch >= '0' && ch <= '9') {
    return true;
  }
  switch(ch) {
    case '!':
    case '#':
    case '$':
    case '%':
    case '&':
    case '(': 
    case ')':
    case '-':
    case '@':
    case '^':
    case '_':
    case '`':
    case '{':
    case '}':
    case '~':
      return true;
    default:
      return false;
  }
}

static char fat32_normalize_sfn_char(char ch, bool* replaced) {
  if(ch >= 'a' && ch <= 'z') {
    ch = (char)(ch - 'a' + 'A');
  }
  if(!fat32_is_valid_sfn_char(ch)) {
    if(replaced) {
      *replaced = true;
    }
    return '_';
  }
  return ch;
}

static size_t fat32_u32_to_string(uint32_t value, char* buffer, size_t capacity) {
  if(buffer == NULL || capacity == 0) {
    return 0;
  }

  char tmp[10];
  size_t len = 0;
  do {
    tmp[len++] = (char)('0' + (value % 10u));
    value /= 10u;
  } while(value != 0u && len < sizeof(tmp));

  if(len >= capacity) {
    len = capacity - 1u;
  }

  for(size_t i = 0; i < len; i++) {
    buffer[i] = tmp[len - 1u - i];
  }
  buffer[len] = '\0';
  return len;
}

#define FAT32_SFN_ATTEMPTS 1000000u
#define FAT32_SFN_WINDOW 256u

static void fat32_sfn_candidate(const uint8_t base[11], size_t base_len,
                                 uint32_t attempt, uint8_t out[11]) {
  memcpy(out, base, 11);
  if(attempt == 0) {
    return;
  }
  char digits[8];
  size_t digits_len = fat32_u32_to_string(attempt, digits, sizeof(digits));
  size_t keep = base_len < 7u - digits_len ? base_len : 7u - digits_len;
  memset(out, ' ', 8);
  memcpy(out, base, keep);
  out[keep] = '~';
  memcpy(out + keep + 1, digits, digits_len);
}

static uint32_t fat32_sfn_suffix(const uint8_t name[11]) {
  size_t suffix = 8;
  for(size_t i = 0; i < 8; i++) {
    if(name[i] == '~') {
      suffix = i + 1;
    }
  }
  uint32_t value = 0;
  for(size_t i = suffix; i < 8 && name[i] != ' '; i++) {
    if(name[i] < '0' || name[i] > '9') {
      return 0;
    }
    value = value * 10u + (uint32_t)(name[i] - '0');
  }
  return value;
}

static bool fat32_choose_sfn(fat32_fs_t* fs, uint32_t start_cluster,
                              uint8_t base[11], size_t base_len, uint32_t* chosen) {
  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }
  // Scan once per 256 candidates with a bounded 32-byte bitmap, preserving
  // the original candidate ordering and the full supported suffix range.
  for(uint32_t first = 0; first < FAT32_SFN_ATTEMPTS; first += FAT32_SFN_WINDOW) {
    uint8_t occupied[FAT32_SFN_WINDOW / 8u] = {0};
    uint32_t cluster = start_cluster;
    bool end = false;
    while(!end && cluster >= 2u && cluster < fs->max_cluster_index) {
      if(!fat32_read_cluster(fs, cluster, buffer)) {
        serial_printf("fat32_choose_sfn: directory read failed cluster=%u\n", cluster);
        kfree(buffer);
        return false;
      }
      const fat32_dir_entry_raw_t* entries = (const fat32_dir_entry_raw_t*)buffer;
      size_t count = fs->cluster_size_bytes / sizeof(*entries);
      for(size_t i = 0; i < count; i++) {
        const fat32_dir_entry_raw_t* entry = &entries[i];
        if(entry->name[0] == 0) {
          end = true;
          break;
        }
        if(entry->name[0] == 0xE5u || entry->attr == 0x0Fu) {
          continue;
        }
        if(first == 0 && memcmp(entry->name, base, 11) == 0) {
          occupied[0] |= 1u;
        }
        uint32_t attempt = fat32_sfn_suffix(entry->name);
        if(attempt == 0 || attempt < first || attempt >= first + FAT32_SFN_WINDOW ||
           attempt >= FAT32_SFN_ATTEMPTS) {
          continue;
        }
        uint8_t candidate[11];
        fat32_sfn_candidate(base, base_len, attempt, candidate);
        if(memcmp(entry->name, candidate, 11) == 0) {
          uint32_t bit = attempt - first;
          occupied[bit / 8u] |= (uint8_t)(1u << (bit % 8u));
        }
      }
      uint32_t next = fat32_get_fat_entry(fs, cluster);
      if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
        break;
      }
      cluster = next;
    }
    for(uint32_t bit = 0; bit < FAT32_SFN_WINDOW && first + bit < FAT32_SFN_ATTEMPTS; bit++) {
      if((occupied[bit / 8u] & (1u << (bit % 8u))) == 0) {
        uint8_t candidate[11];
        *chosen = first + bit;
        fat32_sfn_candidate(base, base_len, *chosen, candidate);
        memcpy(base, candidate, 11);
        kfree(buffer);
        return true;
      }
    }
  }
  serial_printf("fat32_choose_sfn: exhausted short names in directory %u\n", start_cluster);
  kfree(buffer);
  return false;
}

static bool fat32_generate_sfn(fat32_fs_t* fs,
                               uint32_t dir_cluster,
                               const char* name,
                               uint8_t out[11],
                               bool* out_requires_lfn) {
  if(fs == NULL || name == NULL || name[0] == '\0' || out == NULL) {
    return false;
  }

  const char* dot = fat32_strrchr(name, '.');
  size_t name_len = strlen(name);
  size_t base_len = name_len;
  size_t ext_len = 0;

  if(dot != NULL && dot != name) {
    base_len = (size_t)(dot - name);
    if(dot[1] != '\0') {
      ext_len = strlen(dot + 1);
    }
  }

  bool replaced = false;
  bool base_truncated = false;
  bool ext_truncated = false;
  bool lower_seen = false;

  char sanitized_base_full[8];
  size_t sanitized_base_len = 0;
  for(size_t i = 0; i < base_len; i++) {
    char ch = name[i];
    if(ch >= 'a' && ch <= 'z') {
      lower_seen = true;
    }
    if(ch == ' ' || ch == '.') {
      replaced = true;
      ch = '_';
    }
    char normalized = fat32_normalize_sfn_char(ch, &replaced);
    if(sanitized_base_len < sizeof(sanitized_base_full)) {
      sanitized_base_full[sanitized_base_len++] = normalized;
    } else {
      base_truncated = true;
    }
  }

  if(sanitized_base_len == 0) {
    sanitized_base_full[0] = '_';
    sanitized_base_len = 1;
    replaced = true;
  }

  char sanitized_ext[3];
  size_t sanitized_ext_len = 0;
  for(size_t i = 0; i < ext_len; i++) {
    char ch = dot[1 + i];
    if(ch >= 'a' && ch <= 'z') {
      lower_seen = true;
    }
    if(ch == ' ') {
      replaced = true;
      ch = '_';
    }
    char normalized = fat32_normalize_sfn_char(ch, &replaced);
    if(sanitized_ext_len < sizeof(sanitized_ext)) {
      sanitized_ext[sanitized_ext_len++] = normalized;
    } else {
      ext_truncated = true;
    }
  }

  memset(out, ' ', 11);
  size_t copy_base = sanitized_base_len < 8 ? sanitized_base_len : 8;
  for(size_t i = 0; i < copy_base; i++) {
    out[i] = sanitized_base_full[i];
  }
  if(sanitized_base_len > 8) {
    base_truncated = true;
  }
  for(size_t i = 0; i < sanitized_ext_len && i < 3; i++) {
    out[8 + i] = sanitized_ext[i];
  }
  if(sanitized_ext_len > 3) {
    ext_truncated = true;
  }

  bool requires_lfn = base_truncated || ext_truncated || replaced;
  if(lower_seen) {
    requires_lfn = true;
  }

  uint32_t attempt;
  if(!fat32_choose_sfn(fs, dir_cluster, out, sanitized_base_len, &attempt)) {
    return false;
  }
  if(out_requires_lfn) {
    *out_requires_lfn = requires_lfn || attempt > 0;
  }
  return true;
}

static uint8_t fat32_compute_sfn_checksum(const uint8_t sfn[11]) {
  uint8_t sum = 0;
  for(size_t i = 0; i < 11; i++) {
    sum = ((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + sfn[i];
  }
  return sum;
}

/* VFAT limits long names to 255 UTF-16 units, excluding the terminator. */
static bool fat32_encode_lfn(const char *name, uint16_t units[255], size_t *length) {
  size_t n = 0;
  while(*name) {
    uint32_t cp;
    size_t used;
    if(utf8_decode(name, &cp, &used) || cp < 32 || cp == 0xffff ||
       (cp < 128 && strchr("\\/:*?\"<>|", (int)cp))) return false;
    if(n + (cp > 0xffff ? 2u : 1u) > 255) return false;
    if(cp > 0xffff) {
      cp -= 0x10000;
      units[n++] = 0xd800 + (cp >> 10);
      units[n++] = 0xdc00 + (cp & 1023);
    } else units[n++] = cp;
    name += used;
  }
  *length = n;
  return n != 0;
}

static void fat32_fill_lfn_entry(fat32_lfn_entry_t* entry,
                                 uint8_t order,
                                 uint8_t checksum,
                                 const uint16_t* name,
                                 size_t name_len,
                                 size_t chunk_index) {
  memset(entry, 0xFF, sizeof(*entry));
  entry->order = order;
  entry->attr = 0x0Fu;
  entry->type = 0;
  entry->checksum = checksum;
  entry->first_cluster_low = 0;

  size_t start = chunk_index * 13u;
  for(size_t i = 0; i < 13; i++) {
    size_t pos = start + i;
    uint16_t code;
    if(pos < name_len) {
      code = name[pos];
    } else if(pos == name_len) {
      code = 0x0000u;
    } else {
      code = 0xFFFFu;
    }

    if(i < 5) {
      entry->name1[i] = code;
    } else if(i < 11) {
      entry->name2[i - 5] = code;
    } else {
      entry->name3[i - 11] = code;
    }
  }
}

static bool fat32_directory_write_entries(fat32_fs_t* fs,
                                          uint32_t start_cluster,
                                          uint32_t start_index,
                                          const uint8_t* raw_entries,
                                          size_t entry_count,
                                          bool used_end_marker) {
  if(entry_count == 0) {
    return true;
  }

  size_t entries_per_cluster = fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t);
  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  uint32_t cluster = start_cluster;
  uint32_t index = start_index;
  size_t written = 0;

  serial_printf("fat32_directory_write_entries: start_cluster=%u start_index=%u entries=%zu\n",
                start_cluster,
                start_index,
                entry_count);

  while(written < entry_count && cluster >= 2u && cluster < fs->max_cluster_index) {
    if(!fat32_read_cluster(fs, cluster, buffer)) {
      kfree(buffer);
      return false;
    }

    fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
    bool dirty = false;

    while(written < entry_count && index < entries_per_cluster) {
      const uint8_t* src = raw_entries + written * sizeof(fat32_dir_entry_raw_t);
      memcpy(&entries[index], src, sizeof(fat32_dir_entry_raw_t));
      serial_printf("fat32_directory_write_entries: writing entry idx=%u cluster=%u name=%.11s attr=0x%x\n",
                    index,
                    cluster,
                    ((const fat32_dir_entry_raw_t*)src)->name,
                    ((const fat32_dir_entry_raw_t*)src)->attr);
      written++;
      index++;
      dirty = true;
    }

    if(dirty) {
      if(!fat32_write_cluster(fs, cluster, buffer)) {
        kfree(buffer);
        return false;
      }
    }

    if(written == entry_count) {
      break;
    }

    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      kfree(buffer);
      return false;
    }
    cluster = next;
    index = 0;
  }

  if(used_end_marker) {
    uint32_t sentinel_cluster = cluster;
    uint32_t sentinel_index = index;

    while(sentinel_index >= entries_per_cluster) {
      uint32_t next = fat32_get_fat_entry(fs, sentinel_cluster);
      if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
        kfree(buffer);
        return true;
      }
      sentinel_cluster = next;
      sentinel_index -= (uint32_t)entries_per_cluster;
    }

    if(!fat32_read_cluster(fs, sentinel_cluster, buffer)) {
      kfree(buffer);
      return false;
    }
    fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
    memset(&entries[sentinel_index], 0, sizeof(fat32_dir_entry_raw_t));
    serial_printf("fat32_directory_write_entries: restored end marker cluster=%u index=%u\n",
                  sentinel_cluster,
                  sentinel_index);
    if(!fat32_write_cluster(fs, sentinel_cluster, buffer)) {
      kfree(buffer);
      return false;
    }
  }

  kfree(buffer);
  return true;
}

static bool fat32_setup_directory_cluster(fat32_fs_t* fs,
                                          uint32_t cluster,
                                          uint32_t parent_cluster) {
  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }
  memset(buffer, 0, fs->cluster_size_bytes);

  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  memset(&entries[0], 0, sizeof(fat32_dir_entry_raw_t));
  memcpy(entries[0].name, ".          ", 11);
  entries[0].attr = 0x10u;
  entries[0].first_cluster_low = (uint16_t)(cluster & 0xFFFFu);
  entries[0].first_cluster_high = (uint16_t)((cluster >> 16) & 0xFFFFu);

  memset(&entries[1], 0, sizeof(fat32_dir_entry_raw_t));
  memcpy(entries[1].name, "..         ", 11);
  entries[1].attr = 0x10u;
  uint32_t parent = parent_cluster;
  if(parent < 2u) {
    parent = 0;
  }
  entries[1].first_cluster_low = (uint16_t)(parent & 0xFFFFu);
  entries[1].first_cluster_high = (uint16_t)((parent >> 16) & 0xFFFFu);

  bool ok = fat32_write_cluster(fs, cluster, buffer);
  kfree(buffer);
  return ok;
}

typedef struct fat32_dir_entry_info_t {
  char                    name[256];
  bool                    is_directory;
  uint32_t                first_cluster;
  uint32_t                size;
  uint32_t                dir_cluster;
  uint32_t                dir_entry_index;
  uint8_t                 lfn_entries;
  fat32_dir_entry_raw_t   raw_entry;
} fat32_dir_entry_info_t;

static int64_t fat32_days_from_civil(int year, unsigned month, unsigned day) {
  year -= (int)(month <= 2u);
  const int era = (year >= 0) ? year / 400 : (year - 399) / 400;
  const unsigned yoe = (unsigned)(year - era * 400);
  const unsigned doy = (153u * (month + (month > 2u ? -3u : 9u)) + 2u) / 5u + day - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void fat32_civil_from_days(int64_t z, int* year, unsigned* month, unsigned* day) {
  z += 719468;
  const int era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - (int64_t)era * 146097);
  const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
  int y = (int)yoe + era * 400;
  const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
  const unsigned mp = (5u * doy + 2u) / 153u;
  unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
  unsigned m;
  if(mp < 10u) {
    m = mp + 3u;
  } else {
    m = mp - 9u;
  }
  if(m <= 2u) {
    y += 1;
  }
  if(year) {
    *year = y;
  }
  if(month) {
    *month = m;
  }
  if(day) {
    *day = d;
  }
}

static bool fat32_timespec_to_fat_date(const struct timespec* ts, uint16_t* out_date) {
  if(ts == NULL || out_date == NULL) {
    return false;
  }

  int64_t secs = ts->tv_sec;
  int64_t days = secs / 86400;
  int64_t rem = secs % 86400;
  if(rem < 0) {
    rem += 86400;
    days -= 1;
  }

  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  fat32_civil_from_days(days, &year, &month, &day);

  if(year < 1980) {
    year = 1980;
    month = 1;
    day = 1;
  } else if(year > 2107) {
    year = 2107;
    month = 12;
    day = 31;
  }

  if(month == 0) {
    month = 1;
  }
  if(day == 0) {
    day = 1;
  }

  *out_date = (uint16_t)(((year - 1980) & 0x7Fu) << 9 | ((month & 0x0Fu) << 5) | (day & 0x1Fu));
  return true;
}

static bool fat32_timespec_to_fat_time(const struct timespec* ts,
                                       uint16_t* out_time,
                                       uint8_t* out_tenths) {
  if(ts == NULL || out_time == NULL) {
    return false;
  }

  int64_t secs = ts->tv_sec;
  int64_t rem = secs % 86400;
  if(rem < 0) {
    rem += 86400;
  }

  unsigned hour = (unsigned)(rem / 3600);
  rem %= 3600;
  unsigned minute = (unsigned)(rem / 60);
  unsigned second = (unsigned)(rem % 60);

  if(hour > 23u) {
    hour = 23u;
  }
  if(minute > 59u) {
    minute = 59u;
  }
  if(second > 59u) {
    second = 59u;
  }

  unsigned base_seconds = second / 2u;
  if(base_seconds > 29u) {
    base_seconds = 29u;
  }
  *out_time = (uint16_t)((hour << 11) | (minute << 5) | base_seconds);

  if(out_tenths != NULL) {
    unsigned extra_sec = second & 1u;
    unsigned hundredths = (unsigned)(ts->tv_nsec / 10000000ull);
    if(hundredths > 99u) {
      hundredths = 99u;
    }
    unsigned value = extra_sec * 100u + hundredths;
    if(value > 199u) {
      value = 199u;
    }
    *out_tenths = (uint8_t)value;
  }

  return true;
}

static struct timespec fat32_now_timespec(void) {
  uint64_t now_us = unix_time_us();
  struct timespec ts;
  ts.tv_sec = (time_t)(now_us / 1000000ull);
  ts.tv_nsec = (long)((now_us % 1000000ull) * 1000ull);
  return ts;
}

static bool fat32_datetime_to_timespec(uint16_t date,
                                       uint16_t time,
                                       uint8_t tenths,
                                       bool has_time,
                                       struct timespec* out_ts) {
  if(out_ts == NULL || date == 0) {
    return false;
  }

  unsigned day = date & 0x1Fu;
  unsigned month = (date >> 5) & 0x0Fu;
  unsigned year_field = (date >> 9) & 0x7Fu;

  if(day == 0 || month == 0) {
    return false;
  }

  int year = (int)year_field + 1980;
  if(year < 1980) {
    year = 1980;
  } else if(year > 2107) {
    year = 2107;
  }

  int64_t days = fat32_days_from_civil(year, month, day);
  int64_t secs = days * 86400;

  unsigned hour = 0;
  unsigned minute = 0;
  unsigned second = 0;
  unsigned hundredths = 0;

  if(has_time) {
    hour = (time >> 11) & 0x1Fu;
    minute = (time >> 5) & 0x3Fu;
    unsigned base = time & 0x1Fu;
    second = base * 2u;

    if(hour > 23u) {
      hour = 23u;
    }
    if(minute > 59u) {
      minute = 59u;
    }
    if(second > 58u) {
      second = 58u;
    }

    unsigned extra_sec = tenths / 100u;
    if(extra_sec > 1u) {
      extra_sec = 1u;
    }
    second += extra_sec;
    if(second > 59u) {
      second = 59u;
    }

    hundredths = tenths % 100u;
    if(hundredths > 99u) {
      hundredths = 99u;
    }
  }

  secs += (int64_t)hour * 3600;
  secs += (int64_t)minute * 60;
  secs += second;

  out_ts->tv_sec = secs;
  out_ts->tv_nsec = (long)hundredths * 10000000l;
  return true;
}

static bool fat32_select_times(const struct timespec times[2],
                               struct timespec* out_atime,
                               bool* update_atime,
                               struct timespec* out_mtime,
                               bool* update_mtime) {
  struct timespec now = fat32_now_timespec();

  if(times == NULL) {
    if(out_atime) {
      *out_atime = now;
    }
    if(out_mtime) {
      *out_mtime = now;
    }
    if(update_atime) {
      *update_atime = true;
    }
    if(update_mtime) {
      *update_mtime = true;
    }
    return true;
  }

  const struct timespec* spec_a = &times[0];
  const struct timespec* spec_m = &times[1];

  bool ua = true;
  bool um = true;

#ifdef UTIME_OMIT
  if(spec_a->tv_nsec == UTIME_OMIT) {
    ua = false;
  }
#endif
#ifdef UTIME_OMIT
  if(spec_m->tv_nsec == UTIME_OMIT) {
    um = false;
  }
#endif

  if(ua && out_atime) {
#ifdef UTIME_NOW
    if(spec_a->tv_nsec == UTIME_NOW) {
      *out_atime = now;
    } else
#endif
    {
      *out_atime = *spec_a;
    }
  }

  if(um && out_mtime) {
#ifdef UTIME_NOW
    if(spec_m->tv_nsec == UTIME_NOW) {
      *out_mtime = now;
    } else
#endif
    {
      *out_mtime = *spec_m;
    }
  }

  if(update_atime) {
    *update_atime = ua;
  }
  if(update_mtime) {
    *update_mtime = um;
  }

  return ua || um;
}

static void fat32_populate_path_info(const fat32_fs_t* fs,
                                     const fat32_dir_entry_info_t* src,
                                     fs_path_info_t* dst) {
  if(dst == NULL || fs == NULL || src == NULL) {
    return;
  }

  memset(dst, 0, sizeof(*dst));
  dst->is_directory = src->is_directory;
  dst->size = src->size;
  dst->block_size = fs->cluster_size_bytes ? fs->cluster_size_bytes : fs->bytes_per_sector;
  dst->inode = src->first_cluster ? src->first_cluster
                                  : (((uint64_t)src->dir_cluster << 32) | src->dir_entry_index);

  bool read_only = (src->raw_entry.attr & 0x01u) != 0;
  dst->is_read_only = read_only;

  dst->has_mode = true;
  mode_t base_mode = src->is_directory ? S_IFDIR : S_IFREG;
  mode_t perms = src->is_directory ? 0755 : 0644;
  if(read_only) {
    perms &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
  }
  dst->mode = base_mode | perms;

  dst->has_times = false;
  struct timespec tmp = {0, 0};

  if(src->raw_entry.write_date != 0 &&
     fat32_datetime_to_timespec(src->raw_entry.write_date,
                                src->raw_entry.write_time,
                                0,
                                true,
                                &tmp)) {
    dst->mtime = tmp;
    dst->has_times = true;
  }

  if(src->raw_entry.creation_date != 0 &&
     fat32_datetime_to_timespec(src->raw_entry.creation_date,
                                src->raw_entry.creation_time,
                                src->raw_entry.creation_time_tenths,
                                true,
                                &tmp)) {
    dst->ctime = tmp;
    dst->has_times = true;
  }

  if(src->raw_entry.last_access_date != 0 &&
     fat32_datetime_to_timespec(src->raw_entry.last_access_date,
                                0,
                                0,
                                false,
                                &tmp)) {
    dst->atime = tmp;
    dst->has_times = true;
  }

  if(dst->has_times) {
    if(dst->mtime.tv_sec == 0 && dst->ctime.tv_sec != 0) {
      dst->mtime = dst->ctime;
    }
    if(dst->mtime.tv_sec == 0 && dst->atime.tv_sec != 0) {
      dst->mtime = dst->atime;
    }
    if(dst->ctime.tv_sec == 0 && dst->mtime.tv_sec != 0) {
      dst->ctime = dst->mtime;
    }
    if(dst->atime.tv_sec == 0 && dst->mtime.tv_sec != 0) {
      dst->atime = dst->mtime;
    }
  } else {
    memset(&dst->atime, 0, sizeof(dst->atime));
    memset(&dst->mtime, 0, sizeof(dst->mtime));
    memset(&dst->ctime, 0, sizeof(dst->ctime));
  }

  dst->has_dos_attributes = true;
  dst->dos_attributes = src->raw_entry.attr;
  dst->is_hidden = (src->raw_entry.attr & 0x02u) != 0;
  dst->is_system = (src->raw_entry.attr & 0x04u) != 0;
  dst->is_archived = (src->raw_entry.attr & 0x20u) != 0;
}

typedef struct {
  bool     update_attr;
  uint8_t  attr;
  bool     update_write;
  uint16_t write_date;
  uint16_t write_time;
  bool     update_access;
  uint16_t access_date;
  bool     update_creation;
  uint16_t creation_date;
  uint16_t creation_time;
  uint8_t  creation_time_tenths;
} fat32_dir_entry_metadata_update_t;

static bool fat32_apply_metadata_update(fat32_fs_t* fs,
                                        const fat32_dir_entry_info_t* info,
                                        const fat32_dir_entry_metadata_update_t* update,
                                        fat32_dir_entry_raw_t* updated_entry_out) {
  if(fs == NULL || info == NULL || update == NULL) {
    return false;
  }
  if(info->dir_cluster < 2u ||
     info->dir_entry_index >= fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t)) {
    return false;
  }

  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  bool ok = false;
  if(!fat32_read_cluster(fs, info->dir_cluster, buffer)) {
    goto done;
  }

  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* entry = &entries[info->dir_entry_index];

  if(update->update_attr) {
    entry->attr = update->attr;
  }
  if(update->update_write) {
    entry->write_date = update->write_date;
    entry->write_time = update->write_time;
  }
  if(update->update_access) {
    entry->last_access_date = update->access_date;
  }
  if(update->update_creation) {
    entry->creation_date = update->creation_date;
    entry->creation_time = update->creation_time;
    entry->creation_time_tenths = update->creation_time_tenths;
  }

  if(!fat32_write_cluster(fs, info->dir_cluster, buffer)) {
    goto done;
  }

  if(updated_entry_out != NULL) {
    *updated_entry_out = *entry;
  }

  ok = true;

done:
  kfree(buffer);
  return ok;
}

static void fat32_decode_sfn(const uint8_t name[11], char* out, size_t out_capacity) {
  /* The short alias has no encoding tag. Use OEM code page 437. */
  static const uint16_t cp437[128] = {
    0xc7, 0xfc, 0xe9, 0xe2, 0xe4, 0xe0, 0xe5, 0xe7,
    0xea, 0xeb, 0xe8, 0xef, 0xee, 0xec, 0xc4, 0xc5,
    0xc9, 0xe6, 0xc6, 0xf4, 0xf6, 0xf2, 0xfb, 0xf9,
    0xff, 0xd6, 0xdc, 0xa2, 0xa3, 0xa5, 0x20a7, 0x192,
    0xe1, 0xed, 0xf3, 0xfa, 0xf1, 0xd1, 0xaa, 0xba,
    0xbf, 0x2310, 0xac, 0xbd, 0xbc, 0xa1, 0xab, 0xbb,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255d, 0x255c, 0x255b, 0x2510,
    0x2514, 0x2534, 0x252c, 0x251c, 0x2500, 0x253c, 0x255e, 0x255f,
    0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256c, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256b,
    0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580,
    0x3b1, 0xdf, 0x393, 0x3c0, 0x3a3, 0x3c3, 0xb5, 0x3c4,
    0x3a6, 0x398, 0x3a9, 0x3b4, 0x221e, 0x3c6, 0x3b5, 0x2229,
    0x2261, 0xb1, 0x2265, 0x2264, 0x2320, 0x2321, 0xf7, 0x2248,
    0xb0, 0x2219, 0xb7, 0x221a, 0x207f, 0xb2, 0x25a0, 0xa0
  };
  size_t used = 0;
  if(!out_capacity) return;
  for(size_t i = 0; i < 11; ++i) {
    if(name[i] == ' ') continue;
    if(i == 8 && used + 1 < out_capacity) out[used++] = '.';
    uint8_t ch = i == 0 && name[i] == 5 ? 0xe5 : name[i];
    char encoded[4];
    size_t n = utf8_encode(ch < 128 ? ch : cp437[ch - 128], encoded);
    if(used + n >= out_capacity) break;
    memcpy(out + used, encoded, n);
    used += n;
  }
  out[used] = 0;
}

typedef struct {
  uint16_t units[20 * 13];
  uint8_t count, next, checksum;
} fat32_lfn_chain_t;

static void fat32_append_lfn_segment(fat32_lfn_chain_t *chain, const fat32_lfn_entry_t *entry) {
  unsigned n = entry->order & 0x1f;
  if(entry->order & 0x40) {
    chain->count = chain->next = n;
    chain->checksum = entry->checksum;
  }
  if(!n || n > 20 || (entry->order & 0xa0) || n != chain->next ||
     entry->checksum != chain->checksum || entry->type || entry->first_cluster_low) {
    chain->count = chain->next = 0;
    return;
  }
  uint16_t *dst = chain->units + (n - 1) * 13;
  memcpy(dst, entry->name1, 10);
  memcpy(dst + 5, entry->name2, 12);
  memcpy(dst + 11, entry->name3, 4);
  chain->next--;
}

/* 1 = representable, 0 = corrupt chain, -1 = valid but needs the short alias. */
static int fat32_decode_lfn(const fat32_lfn_chain_t *chain, const uint8_t sfn[11],
                             char *out, size_t capacity) {
  if(!chain->count || chain->next || fat32_compute_sfn_checksum(sfn) != chain->checksum)
    return false;
  size_t bytes = 0, limit = chain->count * 13;
  for(size_t i = 0; i < limit; i++) {
    uint32_t cp = chain->units[i];
    if(!cp) {
      if(i < limit - 13 || i > 255) return false;
      while(++i < limit) if(chain->units[i] != 0xffff) return false;
      break;
    }
    if(cp == 0xffff || i >= 255 || cp < 32 ||
       (cp < 128 && strchr("\\/:*?\"<>|", (int)cp))) return false;
    if(cp >= 0xd800 && cp <= 0xdbff) {
      if(++i >= limit || i >= 255) return false;
      uint16_t low = chain->units[i];
      if(low < 0xdc00 || low > 0xdfff) return false;
      cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
    }
    char encoded[4];
    size_t n = utf8_encode(cp, encoded);
    if(!n) return 0;
    if(bytes + n < capacity) memcpy(out + bytes, encoded, n);
    bytes += n;
  }
  if(bytes >= capacity) return -1;
  out[bytes] = 0;
  return bytes != 0;
}

static uint32_t fat32_entry_first_cluster(const fat32_dir_entry_raw_t* raw) {
  uint32_t high = (uint32_t)raw->first_cluster_high << 16;
  uint32_t low = raw->first_cluster_low;
  return high | low;
}

static bool fat32_iterate_directory(const fat32_fs_t* fs,
                                    uint32_t start_cluster,
                                    fs_dir_iter_t iter,
                                    void* context,
                                    fat32_dir_entry_info_t* single_match,
                                    const char* match_name,
                                    bool match_directory_only) {
  uint8_t* cluster_buffer = kmalloc(fs->cluster_size_bytes);
  if(cluster_buffer == NULL) {
    return false;
  }

  uint32_t current_cluster = start_cluster;
  bool result = false;
  // LFN entries and their short entry may span multiple directory clusters.
  fat32_lfn_chain_t lfn = {0};

  while(current_cluster >= 2u && current_cluster < fs->max_cluster_index) {
    if(!fat32_read_cluster(fs, current_cluster, cluster_buffer)) {
      goto cleanup;
    }

    const fat32_dir_entry_raw_t* entry = (const fat32_dir_entry_raw_t*)cluster_buffer;
    size_t entries_per_cluster = fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t);

    for(size_t idx = 0; idx < entries_per_cluster; idx++, entry++) {
      if(entry->name[0] == 0x00) {
        // End of directory entries
        result = true;
        goto cleanup;
      }

      if(entry->name[0] == 0xE5) {
        lfn.count = lfn.next = 0;
        continue;
      }

      if(entry->attr == 0x0F) {
        const fat32_lfn_entry_t* lfn_entry = (const fat32_lfn_entry_t*)entry;
        fat32_append_lfn_segment(&lfn, lfn_entry);
        continue;
      }

      if(entry->attr & 0x08u) {
        // Volume label
        lfn.count = lfn.next = 0;
        continue;
      }

      fat32_dir_entry_info_t info;
      memset(&info, 0, sizeof(info));
      info.dir_cluster = current_cluster;
      info.dir_entry_index = (uint32_t)idx;
      memcpy(&info.raw_entry, entry, sizeof(fat32_dir_entry_raw_t));
      info.is_directory = (entry->attr & 0x10u) != 0;
      info.first_cluster = fat32_entry_first_cluster(entry);
      info.size = entry->file_size;

      if(info.first_cluster == 0 && info.is_directory) {
        info.first_cluster = fs->root_cluster;
      }

      int decoded = fat32_decode_lfn(&lfn, entry->name, info.name, sizeof(info.name));
      if(decoded) info.lfn_entries = lfn.count;
      if(decoded != 1) fat32_decode_sfn(entry->name, info.name, sizeof(info.name));
      lfn.count = lfn.next = 0;

      if(match_name != NULL) {
        if(match_directory_only && !info.is_directory) {
          continue;
        }
        int order;
        if(fat32_name_compare(info.name, match_name, &order)) goto cleanup;
        if(order && decoded == 1) {
          char alias[40]; /* 11 OEM characters, at most three UTF-8 bytes each */
          fat32_decode_sfn(entry->name, alias, sizeof(alias));
          if(fat32_name_compare(alias, match_name, &order)) goto cleanup;
        }
        if(!order) {
          if(single_match) {
            *single_match = info;
          }
          result = true;
          goto cleanup;
        }
        continue;
      }

      if(iter) {
        fs_dir_entry_t public_entry;
        memset(&public_entry, 0, sizeof(public_entry));
        strncpy(public_entry.name, info.name, sizeof(public_entry.name) - 1u);
        public_entry.name[sizeof(public_entry.name) - 1u] = '\0';
        public_entry.is_directory = info.is_directory;
        public_entry.size = info.size;

        serial_printf("fat32_iterate_directory: entry=%s attr=0x%x size=%u\n",
                      info.name,
                      info.raw_entry.attr,
                      info.size);

        if(!iter(&public_entry, context)) {
          result = true;
          goto cleanup;
        }
      }
    }

    uint32_t next = fat32_get_fat_entry(fs, current_cluster);
    if(next >= FAT32_EOC_MARK) {
      break;
    }

    if(next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }

    current_cluster = next;
  }

  result = true;

cleanup:
  kfree(cluster_buffer);
  return result;
}

static bool fat32_find_entry(const fat32_fs_t* fs,
                             uint32_t start_cluster,
                             const char* name,
                             fat32_dir_entry_info_t* out_info,
                             bool require_directory) {
  if(out_info == NULL) {
    return false;
  }
  fat32_dir_entry_info_t tmp;
  memset(&tmp, 0, sizeof(tmp));
  serial_printf("fat32_find_entry: start_cluster=%u name=%s require_dir=%s\n",
                start_cluster,
                name ? name : "(null)",
                require_directory ? "yes" : "no");
  if(!fat32_iterate_directory(fs, start_cluster, NULL, NULL, &tmp, name, require_directory)) {
    serial_printf("fat32_find_entry: iterate failed\n");
    return false;
  }
  serial_printf("fat32_find_entry: result name=%s is_dir=%d cluster=%u size=%u\n",
                tmp.name, tmp.is_directory, tmp.first_cluster, tmp.size);
  if(tmp.name[0] == '\0') {
    return false;
  }
  *out_info = tmp;
  return true;
}

static bool fat32_traverse_path(const fat32_fs_t* fs,
                                const char* path,
                                fat32_dir_entry_info_t* out_info,
                                bool final_must_be_directory) {
  if(path == NULL || path[0] == '\0' || (path[0] == '/' && path[1] == '\0')) {
    if(out_info) {
      memset(out_info, 0, sizeof(*out_info));
      out_info->is_directory = true;
      out_info->first_cluster = fs->root_cluster;
    }
    return true;
  }

  uint32_t current_cluster = fs->root_cluster;
  const char* iter = path;
  char component[256];

  if(*iter == '/') {
    iter++;
  }

  while(*iter != '\0') {
    size_t len = 0;
    while(iter[len] != '\0' && iter[len] != '/') {
      len++;
    }

    if(len == 0) {
      if(iter[len] == '/') {
        iter++;
        continue;
      }
      break;
    }

    if(len >= sizeof(component)) return false;
    memcpy(component, iter, len);
    component[len] = 0;

    fat32_dir_entry_info_t info;
    if(!fat32_find_entry(fs, current_cluster, component, &info, false)) {
      return false;
    }

    if(iter[len] == '\0') {
      if(final_must_be_directory && !info.is_directory) {
        return false;
      }
      if(out_info) {
        *out_info = info;
      }
      return true;
    }

    if(!info.is_directory) {
      return false;
    }

    current_cluster = info.first_cluster;
    iter += len;
    if(*iter == '/') {
      iter++;
    }
  }

  if(out_info) {
    out_info->is_directory = true;
    out_info->first_cluster = current_cluster;
    out_info->dir_cluster = current_cluster;
    out_info->dir_entry_index = 0;
    memset(&out_info->raw_entry, 0, sizeof(out_info->raw_entry));
  }
  return true;
}

static bool fat32_read_chain(const fat32_fs_t* fs,
                             uint32_t start_cluster,
                             size_t file_size,
                             size_t offset,
                             void* buffer,
                             size_t length,
                             size_t* bytes_read) {
  if(buffer == NULL || length == 0) {
    if(bytes_read) {
      *bytes_read = 0;
    }
    return true;
  }

  uint32_t cluster = start_cluster;
  size_t cluster_size = fs->cluster_size_bytes;
  size_t consumed = 0;
  size_t remaining = length;

  if(offset > file_size) {
    if(bytes_read) {
      *bytes_read = 0;
    }
    return true;
  }

  size_t file_remaining = file_size - offset;
  if(length > file_remaining) {
    remaining = file_remaining;
  }

  uint8_t* out = (uint8_t*)buffer;
  uint8_t* cluster_buffer = kmalloc(cluster_size);
  if(cluster_buffer == NULL) {
    return false;
  }

  size_t cluster_index = 0;

  while(cluster >= 2u && cluster < fs->max_cluster_index && remaining > 0) {
    if(!fat32_read_cluster(fs, cluster, cluster_buffer)) {
      kfree(cluster_buffer);
      return false;
    }

    size_t cluster_offset = cluster_index * cluster_size;
    size_t cluster_start = 0;

    if(offset >= cluster_offset + cluster_size) {
      // Entire cluster skipped
      cluster = fat32_get_fat_entry(fs, cluster);
      cluster_index++;
      continue;
    }

    if(offset > cluster_offset) {
      cluster_start = offset - cluster_offset;
    }

    size_t available_in_cluster = cluster_size - cluster_start;
    size_t to_copy = available_in_cluster < remaining ? available_in_cluster : remaining;
    memcpy(out, cluster_buffer + cluster_start, to_copy);
    out += to_copy;
    consumed += to_copy;
    remaining -= to_copy;

    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK) {
      break;
    }
    if(next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
    cluster_index++;
  }

  kfree(cluster_buffer);
  if(bytes_read) {
    *bytes_read = consumed;
  }
  return true;
}

static bool fat32_write_chain(fat32_fs_t* fs,
                              fat32_dir_entry_info_t* info,
                              size_t previous_size,
                              size_t offset,
                              const void* buffer,
                              size_t length,
                              size_t* bytes_written) {
  if(buffer == NULL || length == 0) {
    if(bytes_written) {
      *bytes_written = 0;
    }
    return true;
  }

  if(info->first_cluster == 0 || offset > info->size || length > info->size - offset) {
    return false;
  }

  uint8_t* cluster_buffer = kmalloc(fs->cluster_size_bytes);
  if(cluster_buffer == NULL) {
    return false;
  }

  const uint8_t* in = (const uint8_t*)buffer;
  size_t written = 0;
  uint32_t cluster = info->first_cluster;
  size_t cluster_index = 0;

  while(cluster >= 2u && cluster < fs->max_cluster_index && written < length) {
    if(!fat32_read_cluster(fs, cluster, cluster_buffer)) {
      serial_printf("fat32_write_chain: read_cluster failed cluster=%u\n", cluster);
      kfree(cluster_buffer);
      return false;
    }

    size_t cluster_offset = cluster_index * fs->cluster_size_bytes;
    if(offset >= cluster_offset + fs->cluster_size_bytes) {
      uint32_t next = fat32_get_fat_entry(fs, cluster);
      if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
        break;
      }
      cluster = next;
      cluster_index++;
      continue;
    }

    size_t start = 0;
    if(offset > cluster_offset) {
      start = offset - cluster_offset;
    }

    size_t valid_bytes = 0;
    if(previous_size > cluster_offset) {
      valid_bytes = previous_size - cluster_offset;
      if(valid_bytes > fs->cluster_size_bytes) {
        valid_bytes = fs->cluster_size_bytes;
      }
    }
    if(valid_bytes < start) {
      memset(cluster_buffer + valid_bytes, 0, start - valid_bytes);
    }

    size_t available = fs->cluster_size_bytes - start;
    size_t remaining = length - written;
    size_t to_copy = (available < remaining) ? available : remaining;
    memcpy(cluster_buffer + start, in + written, to_copy);

    if(!fat32_write_cluster(fs, cluster, cluster_buffer)) {
      serial_printf("fat32_write_chain: write_cluster failed cluster=%u\n", cluster);
      kfree(cluster_buffer);
      return false;
    }

    written += to_copy;

    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
    cluster_index++;
  }

  kfree(cluster_buffer);
  if(bytes_written) {
    *bytes_written = written;
  }
  return written == length;
}

static bool fat32_update_dir_entry(fat32_fs_t* fs,
                                   const fat32_dir_entry_info_t* info,
                                   uint32_t new_first_cluster,
                                   uint32_t new_size) {
  if(info->dir_cluster < 2u || info->dir_entry_index >= fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t)) {
    return false;
  }

  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  if(!fat32_read_cluster(fs, info->dir_cluster, buffer)) {
    kfree(buffer);
    return false;
  }

  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  fat32_dir_entry_raw_t* entry = &entries[info->dir_entry_index];

  if(new_first_cluster != UINT32_MAX) {
    entry->first_cluster_low = (uint16_t)(new_first_cluster & 0xFFFFu);
    entry->first_cluster_high = (uint16_t)((new_first_cluster >> 16) & 0xFFFFu);
  }

  if(new_size != UINT32_MAX) {
    entry->file_size = new_size;
  }

  bool ok = fat32_write_cluster(fs, info->dir_cluster, buffer);
  kfree(buffer);
  return ok;
}

static bool fat32_adjust_file_size(fat32_fs_t* fs,
                                   fat32_dir_entry_info_t* info,
                                   size_t new_size,
                                   bool* fat_dirty) {
  size_t old_size = info->size;
  size_t cluster_size = fs->cluster_size_bytes;
  size_t current_clusters = (old_size == 0) ? 0 : ((old_size + cluster_size - 1) / cluster_size);
  size_t required_clusters = (new_size == 0) ? 0 : ((new_size + cluster_size - 1) / cluster_size);

  if(required_clusters == current_clusters) {
    info->size = (uint32_t)new_size;
    if(new_size == 0) {
      info->first_cluster = 0;
    }
    return true;
  }

  if(required_clusters > current_clusters) {
    uint32_t last_cluster = 0;
    if(current_clusters > 0) {
      fat32_count_clusters(fs, info->first_cluster, &last_cluster);
    }

    uint32_t first_new = 0;
    for(size_t i = 0; i < (required_clusters - current_clusters); i++) {
      uint32_t new_cluster = fat32_allocate_cluster(fs);
      if(new_cluster == 0) {
        if(first_new != 0) {
          fat32_free_cluster_chain(fs, first_new);
          if(last_cluster != 0) {
            fat32_set_fat_entry(fs, last_cluster, FAT32_EOC_MARK);
          }
        }
        serial_printf("fat32_adjust_file_size: allocate_cluster failed old_size=%zu new_size=%zu current_clusters=%zu "
                      "required_clusters=%zu first_cluster=%u last_cluster=%u\n",
                      old_size,
                      new_size,
                      current_clusters,
                      required_clusters,
                      info->first_cluster,
                      last_cluster);
        return false;
      }

      if(first_new == 0) {
        first_new = new_cluster;
      }

      if(last_cluster != 0) {
        fat32_set_fat_entry(fs, last_cluster, new_cluster);
      } else {
        info->first_cluster = new_cluster;
      }
      last_cluster = new_cluster;
      fat32_set_fat_entry(fs, new_cluster, FAT32_EOC_MARK);
      if(!fat32_zero_cluster(fs, new_cluster)) {
        fat32_free_cluster_chain(fs, new_cluster);
        if(first_new != new_cluster) {
          fat32_free_cluster_chain(fs, first_new);
        }
        serial_printf("fat32_adjust_file_size: zero_cluster failed new_cluster=%u\n", new_cluster);
        return false;
      }
    }

    if(fat_dirty) {
      *fat_dirty = true;
    }
  } else {
    if(required_clusters == 0) {
      if(info->first_cluster != 0) {
        fat32_free_cluster_chain(fs, info->first_cluster);
        info->first_cluster = 0;
        if(fat_dirty) {
          *fat_dirty = true;
        }
      }
    } else {
      uint32_t last_to_keep = info->first_cluster;
      for(size_t i = 1; i < required_clusters; i++) {
        uint32_t next = fat32_get_fat_entry(fs, last_to_keep);
        if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
          break;
        }
        last_to_keep = next;
      }

      uint32_t next = fat32_get_fat_entry(fs, last_to_keep);
      if(next < FAT32_EOC_MARK && next != FAT32_BAD_CLUSTER && next >= 2u) {
        fat32_free_cluster_chain(fs, next);
      }
      fat32_set_fat_entry(fs, last_to_keep, FAT32_EOC_MARK);
      if(fat_dirty) {
        *fat_dirty = true;
      }
    }
  }

  info->size = (uint32_t)new_size;
  if(new_size == 0) {
    info->first_cluster = 0;
  }
  return true;
}

static bool fat32_create_entry(fat32_fs_t* fs,
                               const char* path,
                               bool exclusive,
                               bool create_directory,
                               fat32_dir_entry_info_t* out_info) {
  if(fs == NULL || path == NULL) {
    return false;
  }

  char path_repr[FAT32_LOG_PATH_MAX];
  const char* printable_path = fat32_debug_path(path, path_repr, sizeof(path_repr));

  char parent[256];
  char name[256];
  if(!fat32_split_path(path, parent, sizeof(parent), name, sizeof(name))) {
    serial_printf("fat32_create_entry: split failed path=%s\n", printable_path);
    return false;
  }

  if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
    serial_printf("fat32_create_entry: invalid name=%s\n", name);
    return false;
  }

  fat32_dir_entry_info_t dir_info;
 if(!fat32_traverse_path(fs, parent, &dir_info, true)) {
    serial_printf("fat32_create_entry: parent missing path=%s parent=%s\n", printable_path, parent);
    return false;
  }

  serial_printf("fat32_create_entry: parent=%s dir_cluster=%u first_cluster=%u\n",
                parent,
                dir_info.dir_cluster,
                dir_info.first_cluster);

  fat32_dir_entry_info_t existing = {0};
  if(!fat32_iterate_directory(fs, dir_info.first_cluster, NULL, NULL, &existing, name, false)) return false;
  if(existing.name[0]) {
    if(exclusive) {
      serial_printf("fat32_create_entry: entry exists path=%s\n", printable_path);
      return false;
    }
    if(existing.is_directory != create_directory) {
      serial_printf("fat32_create_entry: type mismatch path=%s\n", printable_path);
      return false;
    }
    serial_printf("fat32_create_entry: reusing existing entry path=%s\n", printable_path);
    if(out_info) {
      *out_info = existing;
    }
    return true;
  }

  uint8_t sfn[11];
  bool requires_lfn = false;
  if(!fat32_generate_sfn(fs, dir_info.first_cluster, name, sfn, &requires_lfn)) {
    serial_printf("fat32_create_entry: generate_sfn failed path=%s\n", printable_path);
    return false;
  }

  uint16_t units[255];
  size_t name_len;
  if(!fat32_encode_lfn(name, units, &name_len)) return false;
  size_t lfn_entries = requires_lfn ? ((name_len + 12u) / 13u) : 0u;
  size_t total_entries = lfn_entries + 1u;

  uint32_t entry_cluster = 0;
  uint32_t entry_index = 0;
  bool used_end_marker = false;
  if(!fat32_directory_find_free_entries(fs,
                                        dir_info.first_cluster,
                                        (uint32_t)total_entries,
                                        &entry_cluster,
                                        &entry_index,
                                        &used_end_marker)) {
    serial_printf("fat32_create_entry: no free entries path=%s\n", printable_path);
    return false;
  }

  uint8_t* entry_bytes = kmalloc(total_entries * sizeof(fat32_dir_entry_raw_t));
  if(entry_bytes == NULL) {
    return false;
  }

  uint32_t new_dir_cluster = 0;
  if(create_directory) {
    new_dir_cluster = fat32_allocate_cluster(fs);
    if(new_dir_cluster == 0) {
      serial_printf("fat32_create_entry: allocate cluster failed path=%s\n", printable_path);
      kfree(entry_bytes);
      return false;
    }
    if(!fat32_setup_directory_cluster(fs, new_dir_cluster, dir_info.first_cluster)) {
      fat32_set_fat_entry(fs, new_dir_cluster, 0);
      serial_printf("fat32_create_entry: setup directory cluster failed path=%s\n", printable_path);
      kfree(entry_bytes);
      return false;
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
      fat32_lfn_entry_t* lfn_entry = (fat32_lfn_entry_t*)(entry_bytes + i * sizeof(fat32_dir_entry_raw_t));
      fat32_fill_lfn_entry(lfn_entry, order, checksum, units, name_len, chunk_index);
    }
  }

  fat32_dir_entry_raw_t* short_entry =
    (fat32_dir_entry_raw_t*)(entry_bytes + lfn_entries * sizeof(fat32_dir_entry_raw_t));
  memset(short_entry, 0, sizeof(*short_entry));
  memcpy(short_entry->name, sfn, sizeof(short_entry->name));
  short_entry->attr = create_directory ? 0x10u : 0x20u;
  if(create_directory) {
    short_entry->first_cluster_low = (uint16_t)(new_dir_cluster & 0xFFFFu);
    short_entry->first_cluster_high = (uint16_t)((new_dir_cluster >> 16) & 0xFFFFu);
  } else {
    short_entry->first_cluster_low = 0;
    short_entry->first_cluster_high = 0;
  }
  short_entry->file_size = 0;

  bool write_ok = fat32_directory_write_entries(fs,
                                                entry_cluster,
                                                entry_index,
                                                entry_bytes,
                                                total_entries,
                                                used_end_marker);
  kfree(entry_bytes);

  if(!write_ok) {
    if(create_directory && new_dir_cluster != 0) {
      fat32_set_fat_entry(fs, new_dir_cluster, 0);
    }
    serial_printf("fat32_create_entry: write entries failed path=%s\n", printable_path);
    return false;
  }

  bool flush_ok = fat32_flush_fat(fs);
  if(!flush_ok) {
    serial_printf("fat32_create_entry: flush FAT failed path=%s\n", printable_path);
  }

  if(out_info) {
    fat32_dir_entry_info_t info;
    if(fat32_find_entry(fs, dir_info.first_cluster, name, &info, false)) {
      *out_info = info;
    } else {
      serial_printf("fat32_create_entry: post lookup failed path=%s\n", printable_path);
      memset(out_info, 0, sizeof(*out_info));
      strncpy(out_info->name, name, sizeof(out_info->name) - 1u);
      out_info->name[sizeof(out_info->name) - 1u] = '\0';
      out_info->is_directory = create_directory;
      out_info->first_cluster = create_directory ? new_dir_cluster : 0u;
      out_info->size = 0;
      out_info->dir_cluster = entry_cluster;
      out_info->dir_entry_index = entry_index;
    }
  }

  serial_printf("fat32_create_entry: created path=%s attr=%s\n",
                printable_path,
                create_directory ? "dir" : "file");
  return flush_ok;
}

static bool fat32_directory_is_empty(fat32_fs_t* fs, uint32_t start_cluster) {
  if(fs == NULL) {
    return false;
  }

  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  uint32_t cluster = start_cluster;
  bool empty = true;

  while(cluster >= 2u && cluster < fs->max_cluster_index) {
    if(!fat32_read_cluster(fs, cluster, buffer)) {
      empty = false;
      goto cleanup;
    }

    const fat32_dir_entry_raw_t* entries = (const fat32_dir_entry_raw_t*)buffer;
    size_t entries_per_cluster = fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t);
    for(size_t idx = 0; idx < entries_per_cluster; idx++) {
      const fat32_dir_entry_raw_t* entry = &entries[idx];
      uint8_t first = entry->name[0];
      if(first == 0x00u) {
        goto cleanup;
      }
      if(first == 0xE5u || entry->attr == 0x0Fu) {
        continue;
      }

      char decoded[32];
      fat32_decode_sfn(entry->name, decoded, sizeof(decoded));
      if(strcmp(decoded, ".") == 0 || strcmp(decoded, "..") == 0) {
        continue;
      }

      empty = false;
      goto cleanup;
    }

    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
  }

cleanup:
  kfree(buffer);
  return empty;
}

typedef struct fat32_entry_pos_t {
  uint32_t cluster;
  uint32_t index;
} fat32_entry_pos_t;

static bool fat32_mark_entry_deleted(fat32_fs_t* fs, fat32_entry_pos_t pos) {
  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  if(!fat32_read_cluster(fs, pos.cluster, buffer)) {
    kfree(buffer);
    return false;
  }

  fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;
  entries[pos.index].name[0] = 0xE5u;

  bool ok = fat32_write_cluster(fs, pos.cluster, buffer);
  kfree(buffer);
  return ok;
}

static bool fat32_remove_entry_internal(fat32_fs_t* fs,
                                        uint32_t dir_start_cluster,
                                        const fat32_dir_entry_info_t* info) {
  if(fs == NULL || info == NULL) {
    return false;
  }

  const size_t entries_per_cluster = fs->cluster_size_bytes / sizeof(fat32_dir_entry_raw_t);
  uint8_t* buffer = kmalloc(fs->cluster_size_bytes);
  if(buffer == NULL) {
    return false;
  }

  fat32_entry_pos_t history[32];
  size_t history_len = 0;
  const size_t max_history = sizeof(history) / sizeof(history[0]);
  fat32_entry_pos_t targets[32];
  size_t target_count = 0;

  uint32_t cluster = dir_start_cluster;
  bool found = false;

  while(cluster >= 2u && cluster < fs->max_cluster_index) {
    if(!fat32_read_cluster(fs, cluster, buffer)) {
      goto cleanup_fail;
    }

    fat32_dir_entry_raw_t* entries = (fat32_dir_entry_raw_t*)buffer;

    for(uint32_t idx = 0; idx < entries_per_cluster; idx++) {
      uint8_t first = entries[idx].name[0];
      fat32_entry_pos_t pos = { cluster, idx };

      if(cluster == info->dir_cluster && idx == info->dir_entry_index) {
        size_t required = info->lfn_entries;
        if(required > history_len || required + 1u > sizeof(targets) / sizeof(targets[0])) {
          goto cleanup_fail;
        }

        for(size_t i = 0; i < required; i++) {
          targets[i] = history[history_len - required + i];
        }
        targets[required] = pos;
        target_count = required + 1u;
        found = true;
        goto cleanup;
      }

      if(first == 0x00u) {
        goto cleanup;
      }

      if(history_len == max_history) {
        memmove(history, history + 1, (max_history - 1u) * sizeof(fat32_entry_pos_t));
        history_len--;
      }
      history[history_len++] = pos;
    }

    uint32_t next = fat32_get_fat_entry(fs, cluster);
    if(next >= FAT32_EOC_MARK || next == FAT32_BAD_CLUSTER || next < 2u) {
      break;
    }
    cluster = next;
  }

cleanup:
  kfree(buffer);
  if(!found) {
    return false;
  }

  for(size_t i = 0; i < target_count; i++) {
    if(!fat32_mark_entry_deleted(fs, targets[i])) {
      return false;
    }
  }

  return true;

cleanup_fail:
  kfree(buffer);
  return false;
}

static bool fat32_truncate_file_entry(fat32_fs_t* fs, const char* path) {
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, false)) {
    return false;
  }

  if(info.is_directory) {
    return false;
  }

  bool fat_dirty = false;
  if(!fat32_adjust_file_size(fs, &info, 0, &fat_dirty)) {
    return false;
  }

  if(!fat32_update_dir_entry(fs, &info, info.first_cluster, 0)) {
    return false;
  }

  if(fat_dirty) {
    return fat32_flush_fat(fs);
  }
  return true;
}

static int fat32_remove_path(fat32_fs_t* fs,
                             const char* path,
                             bool expect_directory,
                             bool allow_directory) {
  if(fs == NULL || path == NULL) {
    return -EINVAL;
  }

  if(strcmp(path, "/") == 0) {
    return -EBUSY;
  }

  char parent_path[256];
  char name[256];
  if(!fat32_split_path(path, parent_path, sizeof(parent_path), name, sizeof(name))) {
    return -EINVAL;
  }

  fat32_dir_entry_info_t parent_info;
  if(!fat32_traverse_path(fs, parent_path, &parent_info, true)) {
    return -ENOENT;
  }

  uint32_t parent_cluster = parent_info.first_cluster ? parent_info.first_cluster : fs->root_cluster;

  fat32_dir_entry_info_t entry_info;
  if(!fat32_find_entry(fs, parent_cluster, name, &entry_info, false)) {
    return -ENOENT;
  }

  if(entry_info.is_directory) {
    if(!allow_directory) {
      return -EISDIR;
    }
    bool dir_empty = fat32_directory_is_empty(fs, entry_info.first_cluster);
    if(!dir_empty) {
      return -ENOTEMPTY;
    }
    if(!expect_directory && !allow_directory) {
      return -EISDIR;
    }
  } else {
    if(expect_directory) {
      return -ENOTDIR;
    }
  }

  if(!fat32_remove_entry_internal(fs, parent_cluster, &entry_info)) {
    return -EIO;
  }

  bool fat_dirty = false;

  if(entry_info.first_cluster != 0) {
    fat32_free_cluster_chain(fs, entry_info.first_cluster);
    fat_dirty = true;
  }

  if(fat_dirty && !fat32_flush_fat(fs)) {
    return -EIO;
  }

  return 0;
}

static int fat32_remove_file_path(fat32_fs_t* fs, const char* path) {
  return fat32_remove_path(fs, path, false, false);
}

static int fat32_remove_directory_path(fat32_fs_t* fs, const char* path) {
  return fat32_remove_path(fs, path, true, true);
}

static int fat32_rename_path(fat32_fs_t* fs, const char* old_path, const char* new_path) {
  if(fs == NULL || old_path == NULL || new_path == NULL) {
    return -EINVAL;
  }

  if(strcmp(old_path, new_path) == 0) {
    return 0;
  }

  char src_parent[256];
  char src_name[256];
  if(!fat32_split_path(old_path, src_parent, sizeof(src_parent), src_name, sizeof(src_name))) {
    return -EINVAL;
  }

  if(src_name[0] == '\0') {
    return -EINVAL;
  }

  fat32_dir_entry_info_t src_parent_info;
  if(!fat32_traverse_path(fs, src_parent, &src_parent_info, true)) {
    return -ENOENT;
  }

  uint32_t src_parent_cluster = src_parent_info.first_cluster ? src_parent_info.first_cluster : fs->root_cluster;

  fat32_dir_entry_info_t src_info;
  if(!fat32_find_entry(fs, src_parent_cluster, src_name, &src_info, false)) {
    return -ENOENT;
  }

  if(src_info.is_directory) {
    return -EISDIR;
  }

  char dst_parent[256];
  char dst_name[256];
  if(!fat32_split_path(new_path, dst_parent, sizeof(dst_parent), dst_name, sizeof(dst_name))) {
    return -EINVAL;
  }

  if(dst_name[0] == '\0') {
    return -EINVAL;
  }

  fat32_dir_entry_info_t dst_parent_info;
  if(!fat32_traverse_path(fs, dst_parent, &dst_parent_info, true)) {
    return -ENOENT;
  }

  uint32_t dst_parent_cluster = dst_parent_info.first_cluster ? dst_parent_info.first_cluster : fs->root_cluster;

  if(src_parent_cluster == dst_parent_cluster && strcmp(src_name, dst_name) == 0) {
    return 0;
  }

  fat32_dir_entry_info_t dst_existing = {0};
  if(!fat32_iterate_directory(fs, dst_parent_cluster, NULL, NULL, &dst_existing, dst_name, false))
    return -EIO;
  if(dst_existing.name[0]) {
    if(src_info.dir_cluster == dst_existing.dir_cluster &&
       src_info.dir_entry_index == dst_existing.dir_entry_index) return 0;
    if(dst_existing.is_directory) {
      return -EISDIR;
    }

    int remove_rc = fat32_remove_file_path(fs, new_path);
    if(remove_rc != 0) {
      return remove_rc;
    }
  }

  fat32_dir_entry_info_t dst_info;
  if(!fat32_create_entry(fs, new_path, true, false, &dst_info)) {
    return -EIO;
  }

  if(!fat32_remove_entry_internal(fs, src_parent_cluster, &src_info)) {
    fat32_remove_entry_internal(fs, dst_parent_cluster, &dst_info);
    return -EIO;
  }

  if(!fat32_update_dir_entry(fs, &dst_info, src_info.first_cluster, src_info.size)) {
    fat32_dir_entry_info_t restore_info;
    if(fat32_create_entry(fs, old_path, true, false, &restore_info)) {
      fat32_update_dir_entry(fs, &restore_info, src_info.first_cluster, src_info.size);
    }
    fat32_remove_entry_internal(fs, dst_parent_cluster, &dst_info);
    return -EIO;
  }

  return 0;
}

int fat32_unlink_adapter(void* fs_ctx, const char* path) {
  if(fs_ctx == NULL || path == NULL) {
    return -EINVAL;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  fat32_fs_t* fs = &mount->fat32;

  const char* effective = path;
  if(effective[0] == '/' && effective[1] != '\0') {
    effective++;
  }

  int rc = fat32_remove_file_path(fs, effective);
  if(rc == -ENOENT && effective != path) {
    rc = fat32_remove_file_path(fs, path);
  }
  return rc;
}

int fat32_rmdir_adapter(void* fs_ctx, const char* path) {
  if(fs_ctx == NULL || path == NULL) {
    return -EINVAL;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  fat32_fs_t* fs = &mount->fat32;

  const char* effective = path;
  if(effective[0] == '/' && effective[1] != '\0') {
    effective++;
  }

  int rc = fat32_remove_directory_path(fs, effective);
  if(rc == -ENOENT && effective != path) {
    rc = fat32_remove_directory_path(fs, path);
  }
  return rc;
}

int fat32_mkdir_adapter(void* fs_ctx, const char* path, bool exclusive, mode_t mode) {
  (void)mode;
  if(fs_ctx == NULL || path == NULL) {
    return -EINVAL;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  fat32_fs_t* fs = &mount->fat32;

  const char* effective = path;
  if(effective[0] == '/' && effective[1] != '\0') {
    effective++;
  }

  char parent[256];
  char name[256];
  if(!fat32_split_path(effective, parent, sizeof(parent), name, sizeof(name))) {
    return -EINVAL;
  }

  if(name[0] == '\0') {
    return -EINVAL;
  }

  fat32_dir_entry_info_t dir_info;
  if(!fat32_traverse_path(fs, parent, &dir_info, true)) {
    return -ENOENT;
  }

  fat32_dir_entry_info_t existing;
  if(fat32_find_entry(fs, dir_info.first_cluster, name, &existing, false)) {
    return -EEXIST;
  }

  if(fat32_create_entry(fs, effective, exclusive, true, NULL)) {
    return 0;
  }

  if(effective != path) {
    if(fat32_create_entry(fs, path, exclusive, true, NULL)) {
      return 0;
    }
  }

  return -EIO;
}

int fat32_rename_adapter(void* fs_ctx, const char* old_path, const char* new_path) {
  if(fs_ctx == NULL || old_path == NULL || new_path == NULL) {
    return -EINVAL;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  fat32_fs_t* fs = &mount->fat32;

  int rc = fat32_rename_path(fs, old_path, new_path);
  if(rc == -ENOENT && old_path[0] == '/' && old_path[1] != '\0') {
    rc = fat32_rename_path(fs, old_path + 1, new_path);
  }
  if(rc == -ENOENT && new_path[0] == '/' && new_path[1] != '\0') {
    rc = fat32_rename_path(fs, old_path, new_path + 1);
  }
  if(rc == -ENOENT && old_path[0] == '/' && old_path[1] != '\0'
     && new_path[0] == '/' && new_path[1] != '\0') {
    rc = fat32_rename_path(fs, old_path + 1, new_path + 1);
  }

  return rc;
}

bool fs_mount_fat32_partition(block_device_t* device,
                              uint32_t partition_index,
                              fs_mount_t** out_mount) {
  if(device == NULL || out_mount == NULL) {
    return false;
  }

  if(device->block_size == 0) {
    return false;
  }

  uint8_t* sector_buffer = kmalloc(device->block_size);
  if(sector_buffer == NULL) {
    return false;
  }

  gpt_header_t header;
  if(!gpt_read_header(device, &header, sector_buffer)) {
    kfree(sector_buffer);
    return false;
  }

  gpt_entry_t entry;
  if(!gpt_read_entry(device, &header, partition_index, sector_buffer, &entry)) {
    kfree(sector_buffer);
    return false;
  }

  if(fat32_is_guid_zero(entry.type_guid)) {
    kfree(sector_buffer);
    return false;
  }

  fs_mount_t* mount = NULL;
  bool ok = fat32_mount_from_partition(device, &entry, sector_buffer, &mount);
  kfree(sector_buffer);

  if(!ok) {
    return false;
  }

  *out_mount = mount;
  return true;
}

bool fs_mount_fat32_slice(block_device_t* device, fs_mount_t** out) {
  if(!device || !device->parent || !device->block_count || device->block_size < 512) { return false; }
  gpt_entry_t span = {.last_lba = device->block_count-1};
  uint8_t* sector = kmalloc(device->block_size);
  if(!sector) { return false; }
  bool ok = fat32_mount_from_partition(device, &span, sector, out);
  kfree(sector);
  return ok;
}

bool fs_mount_fat32_first(block_device_t* device, fs_mount_t** out_mount) {
  if(device == NULL || out_mount == NULL) {
    return false;
  }

  uint8_t* sector_buffer = kmalloc(device->block_size);
  if(sector_buffer == NULL) {
    return false;
  }

  gpt_header_t header;
  if(!gpt_read_header(device, &header, sector_buffer)) {
    kfree(sector_buffer);
    return false;
  }

  gpt_entry_t entry;
  for(uint32_t index = 0; index < header.number_of_partition_entries; index++) {
    if(!gpt_read_entry(device, &header, index, sector_buffer, &entry)) {
      continue;
    }
    if(fat32_is_guid_zero(entry.type_guid)) {
      continue;
    }

    fs_mount_t* mount = NULL;
    if(fat32_mount_from_partition(device, &entry, sector_buffer, &mount)) {
      kfree(sector_buffer);
      *out_mount = mount;
      return true;
    }
  }

  kfree(sector_buffer);
  return false;
}

fs_type_t fs_mount_type(const fs_mount_t* mount) {
  if(mount == NULL) {
    return FS_TYPE_UNKNOWN;
  }
  return mount->type;
}

void fs_unmount(fs_mount_t* mount) {
  if(mount == NULL) {
    return;
  }

  if(mount->type == FS_TYPE_FAT32) {
    fat32_fs_t* fs = &mount->fat32;
    block_device_put(fs->device);
    if(fs->fat_table) {
      kfree(fs->fat_table);
      fs->fat_table = NULL;
      fs->fat_table_bytes = 0;
    }
  }

  kfree(mount);
}

bool fs_list_directory(const fs_mount_t* mount,
                       const char* path,
                       fs_dir_iter_t iter,
                       void* context) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32) {
    return false;
  }

  const fat32_fs_t* fs = &mount->fat32;
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, true)) {
    return false;
  }

  uint32_t cluster = info.first_cluster ? info.first_cluster : fs->root_cluster;
  return fat32_iterate_directory(fs, cluster, iter, context, NULL, NULL, false);
}

bool fs_file_read(const fs_mount_t* mount,
                  const char* path,
                  size_t offset,
                  void* buffer,
                  size_t length,
                  size_t* bytes_read) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32 || buffer == NULL) {
    return false;
  }

  const fat32_fs_t* fs = &mount->fat32;
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, false)) {
    return false;
  }

  if(info.is_directory) {
    return false;
  }

  serial_printf("fs_file_read: path=%s offset=%lu len=%lu first_cluster=%u size=%u\n",
                path ? path : "(null)",
                (unsigned long)offset,
                (unsigned long)length,
                info.first_cluster,
                info.size);
  bool ok = fat32_read_chain(fs, info.first_cluster, info.size, offset, buffer, length, bytes_read);
  if(ok) {
    size_t got = bytes_read ? *bytes_read : 0u;
    serial_printf("fs_file_read: ok path=%s bytes=%lu\n",
                  path ? path : "(null)",
                  (unsigned long)got);
  } else {
    serial_printf("fs_file_read: failed path=%s\n", path ? path : "(null)");
  }
  return ok;
}

bool fs_file_read_all(const fs_mount_t* mount,
                      const char* path,
                      void** out_buffer,
                      size_t* out_size) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32 || out_buffer == NULL || out_size == NULL) {
    return false;
  }

  const fat32_fs_t* fs = &mount->fat32;
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, false)) {
    return false;
  }

  if(info.is_directory) {
    return false;
  }

  void* buffer = kmalloc(info.size + 1u);
  if(buffer == NULL) {
    return false;
  }

  size_t bytes_read = 0;
  if(!fat32_read_chain(fs, info.first_cluster, info.size, 0, buffer, info.size, &bytes_read)) {
    kfree(buffer);
    return false;
  }

  if(bytes_read < info.size) {
    memset((uint8_t*)buffer + bytes_read, 0, info.size - bytes_read);
  }

  ((uint8_t*)buffer)[info.size] = '\0';
  *out_buffer = buffer;
  *out_size = info.size;
  return true;
}

bool fs_file_write(const fs_mount_t* mount,
                   const char* path,
                   size_t offset,
                   const void* buffer,
                   size_t length,
                   size_t* bytes_written) {
  serial_printf("fs_file_write: entry path=%s offset=%lu len=%lu\n",
                path ? path : "(null)",
                (unsigned long)offset,
                (unsigned long)length);
  if(mount == NULL || mount->type != FS_TYPE_FAT32) {
    return false;
  }

  if(length == 0) {
    if(bytes_written) {
      *bytes_written = 0;
    }
    return true;
  }

  if(buffer == NULL) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, false)) {
    serial_printf("fs_file_write: traverse failed path=%s\n", path ? path : "(null)");
    return false;
  }

  if(info.is_directory) {
    serial_printf("fs_file_write: refused write to directory path=%s\n", path ? path : "(null)");
    return false;
  }

  size_t original_size = info.size;
  size_t target_end = offset + length;
  bool fat_dirty = false;
  if(target_end > info.size) {
    if(!fat32_adjust_file_size(fs, &info, target_end, &fat_dirty)) {
      serial_printf("fs_file_write: adjust_file_size failed path=%s offset=%lu len=%lu original=%lu target=%lu\n",
                    path ? path : "(null)",
                    (unsigned long)offset,
                    (unsigned long)length,
                    (unsigned long)original_size,
                    (unsigned long)target_end);
      return false;
    }
  }

  size_t written = 0;
  if(!fat32_write_chain(fs, &info, original_size, offset, buffer, length, &written)) {
    serial_printf("fs_file_write: write_chain failed path=%s offset=%lu len=%lu written=%lu first_cluster=%u\n",
                  path ? path : "(null)",
                  (unsigned long)offset,
                  (unsigned long)length,
                  (unsigned long)written,
                  info.first_cluster);
    if(bytes_written) {
      *bytes_written = 0;
    }
    return false;
  }

  if(offset + written > info.size) {
    info.size = (uint32_t)(offset + written);
  }

  if(!fat32_update_dir_entry(fs, &info, info.first_cluster, info.size)) {
    serial_printf("fs_file_write: update_dir_entry failed path=%s cluster=%u size=%u\n",
                  path ? path : "(null)",
                  info.first_cluster,
                  info.size);
    return false;
  }

  if(fat_dirty) {
    if(!fat32_flush_fat(fs)) {
    serial_printf("fs_file_write: flush_fat failed path=%s\n", path ? path : "(null)");
      return false;
    }
  }

  if(bytes_written) {
    *bytes_written = written;
  }

  if(written != length) {
    serial_printf("fs_file_write: short write path=%s requested=%lu written=%lu\n",
                  path ? path : "(null)",
                  (unsigned long)length,
                  (unsigned long)written);
  } else {
    serial_printf("fs_file_write: complete path=%s bytes=%lu\n",
                  path ? path : "(null)",
                  (unsigned long)written);
  }

  return written == length;
}

bool fs_file_write_all(const fs_mount_t* mount,
                       const char* path,
                       const void* buffer,
                       size_t size) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32) {
    return false;
  }

  if(size > 0 && buffer == NULL) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, false)) {
    return false;
  }

  if(info.is_directory) {
    return false;
  }

  size_t original_size = info.size;
  bool fat_dirty = false;
  if(!fat32_adjust_file_size(fs, &info, size, &fat_dirty)) {
    return false;
  }

  size_t written = 0;
  if(size > 0) {
    if(!fat32_write_chain(fs, &info, original_size, 0, buffer, size, &written)) {
      return false;
    }
  }

  if(!fat32_update_dir_entry(fs, &info, info.first_cluster, info.size)) {
    return false;
  }

  if(fat_dirty) {
    if(!fat32_flush_fat(fs)) {
      return false;
    }
  }

  return size == written;
}

bool fs_file_stat(const fs_mount_t* mount, const char* path, size_t* out_size) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32 || out_size == NULL || path == NULL) {
    return false;
  }

  const fat32_fs_t* fs = &mount->fat32;
  fat32_dir_entry_info_t info;
  if(!fat32_traverse_path(fs, path, &info, false)) {
    return false;
  }

  if(info.is_directory) {
    return false;
  }

  *out_size = info.size;
  return true;
}

bool fs_path_info(const fs_mount_t* mount, const char* path, fs_path_info_t* out_info) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32 || out_info == NULL) {
    return false;
  }

  const fat32_fs_t* fs = &mount->fat32;
  const char* effective = path;
  if(effective == NULL || effective[0] == '\0') {
    effective = "/";
  }

  fat32_dir_entry_info_t info;
  bool ok = fat32_traverse_path(fs, effective, &info, false);
  if(!ok && effective[0] == '/' && effective[1] != '\0') {
    ok = fat32_traverse_path(fs, effective + 1, &info, false);
  }
  if(!ok) {
    return false;
  }

  fat32_populate_path_info(fs, &info, out_info);
  if(out_info->block_size == 0) {
    out_info->block_size =
      fs->bytes_per_sector ? fs->bytes_per_sector : 512u;
  }
  return true;
}

bool fs_file_create(const fs_mount_t* mount, const char* path, bool exclusive) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32 || path == NULL) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  char path_repr[FAT32_LOG_PATH_MAX];
  const char* printable_path = fat32_debug_path(path, path_repr, sizeof(path_repr));
  serial_printf("fs_file_create: path=%s ptr=%p exclusive=%s\n",
                printable_path,
                (void*)path,
                exclusive ? "yes" : "no");
  bool ok = fat32_create_entry(fs, path, exclusive, false, NULL);
  serial_printf("fs_file_create: result=%s path=%s\n",
                ok ? "ok" : "fail",
                printable_path);
  return ok;
}

typedef struct {
  fat32_fs_t* fs;
  fat32_dir_entry_info_t info;
  size_t position;
  int flags;
} fat32_stream_t;

static const file_ops_t fat32_stream_file_ops;
static file_t* fat32_stream_create(fat32_fs_t* fs,
                                   const fat32_dir_entry_info_t* info,
                                   int flags);

static int fat32_stream_chmod(file_t* file, mode_t mode) {
  if(file == NULL) {
    return -EINVAL;
  }

  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream == NULL || stream->fs == NULL) {
    return -EINVAL;
  }

  uint8_t current_attr = stream->info.raw_entry.attr;
  bool make_read_only = (mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0;
  uint8_t new_attr = current_attr;

  if(make_read_only) {
    new_attr |= FAT32_ATTR_READ_ONLY;
  } else {
    new_attr &= (uint8_t)~FAT32_ATTR_READ_ONLY;
  }

  if(new_attr == current_attr) {
    return 0;
  }

  fat32_dir_entry_metadata_update_t update;
  memset(&update, 0, sizeof(update));
  update.update_attr = true;
  update.attr = new_attr;

  fat32_dir_entry_raw_t updated_entry;
  if(!fat32_apply_metadata_update(stream->fs, &stream->info, &update, &updated_entry)) {
    return -EIO;
  }

  stream->info.raw_entry = updated_entry;
  return 0;
}

static int fat32_update_entry_times(fat32_fs_t* fs,
                                    fat32_dir_entry_info_t* info,
                                    const struct timespec times[2]) {
  if(fs == NULL || info == NULL) {
    return -EINVAL;
  }

  struct timespec atime = {0};
  struct timespec mtime = {0};
  bool update_atime = false;
  bool update_mtime = false;
  if(!fat32_select_times(times, &atime, &update_atime, &mtime, &update_mtime)) {
    return 0;
  }

  fat32_dir_entry_metadata_update_t update;
  memset(&update, 0, sizeof(update));

  if(update_mtime) {
    uint16_t write_date = 0;
    uint16_t write_time = 0;
    if(!fat32_timespec_to_fat_date(&mtime, &write_date) ||
       !fat32_timespec_to_fat_time(&mtime, &write_time, NULL)) {
      return -EINVAL;
    }
    update.update_write = true;
    update.write_date = write_date;
    update.write_time = write_time;
  }

  if(update_atime) {
    uint16_t access_date = 0;
    if(!fat32_timespec_to_fat_date(&atime, &access_date)) {
      return -EINVAL;
    }
    update.update_access = true;
    update.access_date = access_date;
  }

  if(update_mtime) {
    uint16_t creation_date = 0;
    uint16_t creation_time = 0;
    uint8_t creation_tenths = 0;
    if(!fat32_timespec_to_fat_date(&mtime, &creation_date) ||
       !fat32_timespec_to_fat_time(&mtime, &creation_time, &creation_tenths)) {
      return -EINVAL;
    }
    update.update_creation = true;
    update.creation_date = creation_date;
    update.creation_time = creation_time;
    update.creation_time_tenths = creation_tenths;
  }

  uint8_t new_attr = info->raw_entry.attr;
  if(update_mtime && !info->is_directory) {
    new_attr |= FAT32_ATTR_ARCHIVE;
  }
  if(new_attr != info->raw_entry.attr) {
    update.update_attr = true;
    update.attr = new_attr;
  }

  if(!update.update_attr && !update.update_write && !update.update_access && !update.update_creation) {
    return 0;
  }

  fat32_dir_entry_raw_t updated_entry;
  if(!fat32_apply_metadata_update(fs, info, &update, &updated_entry)) {
    return -EIO;
  }

  info->raw_entry = updated_entry;
  return 0;
}

static int fat32_stream_utimens(file_t* file, const struct timespec times[2]) {
  if(file == NULL) {
    return -EINVAL;
  }

  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream == NULL || stream->fs == NULL) {
    return -EINVAL;
  }

  return fat32_update_entry_times(stream->fs, &stream->info, times);
}

static file_t* fat32_stream_create(fat32_fs_t* fs,
                                   const fat32_dir_entry_info_t* info,
                                   int flags) {
  if(fs == NULL || info == NULL) {
    return NULL;
  }

  fat32_stream_t* stream = kmalloc(sizeof(fat32_stream_t));
  if(stream == NULL) {
    return NULL;
  }
  memset(stream, 0, sizeof(*stream));
  stream->fs = fs;
  stream->info = *info;
  stream->position = 0;
  stream->flags = flags;

  if((flags & O_APPEND) != 0) {
    stream->position = stream->info.size;
  }

  int accmode = flags & O_ACCMODE;
  bool readable = (accmode == O_RDONLY || accmode == O_RDWR);
  bool writable = (accmode == O_WRONLY || accmode == O_RDWR);
  uint32_t mode = 0;
  if(readable) {
    mode |= FILE_MODE_READ;
  }
  if(writable) {
    mode |= FILE_MODE_WRITE;
  }

  file_t* file = file_create(&fat32_stream_file_ops, stream, mode);
  if(file == NULL) {
    kfree(stream);
    return NULL;
  }

  return file;
}

static int64_t fat32_stream_read(file_t* file, void* buffer, size_t length) {
  if(file == NULL || buffer == NULL) {
    return -EINVAL;
  }
  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream == NULL) {
    return -EINVAL;
  }
  if(length == 0) {
    return 0;
  }

  if(stream->position >= stream->info.size) {
    return 0;
  }

  unsigned long pos = (unsigned long)stream->position;
  unsigned long req = (unsigned long)length;
  unsigned long size = (unsigned long)stream->info.size;
  serial_printf("fat32_stream_read: path=%s pos=%lu len=%lu size=%lu\n",
                stream->info.name,
                pos,
                req,
                size);

  size_t to_read = length;
  size_t remaining = stream->info.size - stream->position;
  if(to_read > remaining) {
    to_read = remaining;
  }

  size_t bytes = 0;
  if(to_read > 0) {
    if(!fat32_read_chain(stream->fs,
                         stream->info.first_cluster,
                         stream->info.size,
                         stream->position,
                         buffer,
                         to_read,
                         &bytes)) {
      return -EIO;
    }
  }

  stream->position += bytes;
  serial_printf("fat32_stream_read: read=%lu new_pos=%lu\n",
                (unsigned long)bytes,
                (unsigned long)stream->position);
  return (int64_t)bytes;
}

static int64_t fat32_stream_read_at(file_t* file, void* buffer, size_t length, size_t offset) {
  if(file == NULL || file->private_data == NULL) {
    return -EINVAL;
  }
  fat32_stream_t state = *(fat32_stream_t*)file->private_data;
  state.position = offset;
  file_t view = *file;
  view.private_data = &state;
  return fat32_stream_read(&view, buffer, length);
}

static int64_t fat32_stream_write(file_t* file, const void* buffer, size_t length) {
  if(file == NULL || buffer == NULL) {
    return -EINVAL;
  }

  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream == NULL) {
    return -EINVAL;
  }

  int accmode = stream->flags & O_ACCMODE;
  bool writable = (accmode == O_WRONLY || accmode == O_RDWR);
  if(!writable) {
    serial_printf("fat32_stream_write: write denied flags=0x%x accmode=%d\n", stream->flags, accmode);
    return -EBADF;
  }

  if(length == 0) {
    return 0;
  }

  if(stream->flags & O_APPEND) {
    stream->position = stream->info.size;
  }

  if(stream->position > SIZE_MAX - length) {
    return -EFBIG;
  }

  size_t original_size = stream->info.size;
  size_t target_end = stream->position + length;
  bool fat_dirty = false;
  if(target_end > stream->info.size) {
    if(!fat32_adjust_file_size(stream->fs, &stream->info, target_end, &fat_dirty)) {
      serial_printf("fat32_stream_write: adjust_file_size failed current_size=%u target_end=%zu length=%zu\n",
                    stream->info.size,
                    target_end,
                    length);
      return -ENOSPC;
    }
  }

  size_t written = 0;
  if(!fat32_write_chain(stream->fs,
                        &stream->info,
                        original_size,
                        stream->position,
                        buffer,
                        length,
                        &written)) {
    serial_printf("fat32_stream_write: write_chain failed first_cluster=%u pos=%zu len=%zu wrote=%zu\n",
                  stream->info.first_cluster,
                  stream->position,
                  length,
                  written);
    return -EIO;
  }

  stream->position += written;
  if(stream->position > stream->info.size) {
    stream->info.size = (uint32_t)stream->position;
  }

  if(!fat32_update_dir_entry(stream->fs,
                             &stream->info,
                             stream->info.first_cluster,
                             stream->info.size)) {
    serial_printf("fat32_stream_write: update_dir_entry failed cluster=%u size=%u\n",
                  stream->info.first_cluster,
                  stream->info.size);
    return -EIO;
  }

  if(fat_dirty) {
    if(!fat32_flush_fat(stream->fs)) {
      serial_printf("fat32_stream_write: flush_fat failed\n");
      return -EIO;
    }
  }

  return (int64_t)written;
}

static int64_t fat32_stream_seek(file_t* file, int64_t offset, int whence) {
  if(file == NULL) {
    return -EINVAL;
  }
  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream == NULL) {
    return -EINVAL;
  }

  int64_t base = 0;
  switch(whence) {
    case SEEK_SET:
      base = 0;
      break;
    case SEEK_CUR:
      base = (int64_t)stream->position;
      break;
    case SEEK_END:
      base = (int64_t)stream->info.size;
      break;
    default:
      return -EINVAL;
  }

  int64_t new_pos = base + offset;
  if(new_pos < 0) {
    return -EINVAL;
  }
  stream->position = (size_t)new_pos;
  return new_pos;
}

static int fat32_stream_stat(file_t* file, struct stat* out_stat) {
  if(file == NULL || out_stat == NULL) {
    return -EINVAL;
  }

  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream == NULL || stream->fs == NULL) {
    return -EINVAL;
  }

  fs_path_info_t info;
  fat32_populate_path_info(stream->fs, &stream->info, &info);
  if(info.block_size == 0) {
    const fat32_fs_t* fs = stream->fs;
    uint32_t fallback = (fs != NULL && fs->bytes_per_sector != 0) ? fs->bytes_per_sector : 512u;
    info.block_size = fallback;
  }
  fs_path_info_to_stat(&info, out_stat);
  return 0;
}

static int fat32_stream_close(file_t* file) {
  if(file == NULL) {
    return 0;
  }
  fat32_stream_t* stream = (fat32_stream_t*)file->private_data;
  if(stream != NULL) {
    kfree(stream);
    file->private_data = NULL;
  }
  return 0;
}

static const file_ops_t fat32_stream_file_ops = {
  .read = fat32_stream_read,
  .read_at = fat32_stream_read_at,
  .write = fat32_stream_write,
  .close = fat32_stream_close,
  .seek = fat32_stream_seek,
  .ioctl = NULL,
  .mmap = NULL,
  .stat = fat32_stream_stat,
  .chmod = fat32_stream_chmod,
  .utimens = fat32_stream_utimens,
};

int fat32_open_adapter(void* fs_ctx, const char* path, int flags, mode_t create_mode, file_t** out_file) {
  if(out_file == NULL) {
    return -EINVAL;
  }
  *out_file = NULL;

  if(fs_ctx == NULL || path == NULL) {
    return -EINVAL;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  fat32_fs_t* fs = &mount->fat32;

  int accmode = flags & O_ACCMODE;
  bool wants_write = (accmode == O_WRONLY || accmode == O_RDWR);
  bool wants_metadata = (flags & (O_CREAT | O_TRUNC)) != 0;

  if(wants_write || wants_metadata) {
    return -ENOSYS;
  }

  fat32_dir_entry_info_t info;
  bool ok = fat32_traverse_path(fs, path, &info, false);
  if(!ok && path[0] == '/' && path[1] != '\0') {
    ok = fat32_traverse_path(fs, path + 1, &info, false);
  }
  if(!ok) {
    return -ENOENT;
  }

  if(info.is_directory) {
    serial_printf("fat32_open_adapter: path=%s name=%s attr=0x%x is_directory=%d\n",
                  path,
                  info.name,
                  info.raw_entry.attr,
                  info.is_directory);
    return -EISDIR;
  }

  file_t* file = fat32_stream_create(fs, &info, flags);
  if(file == NULL) {
    return -ENOMEM;
  }

  *out_file = file;
  return 0;
}

bool fs_file_truncate(const fs_mount_t* mount, const char* path) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32 || path == NULL) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  return fat32_truncate_file_entry(fs, path);
}

bool fs_directory_create(const fs_mount_t* mount, const char* path, bool exclusive) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  return fat32_create_entry(fs, path, exclusive, true, NULL);
}

bool fs_path_unlink(const fs_mount_t* mount, const char* path) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  return fat32_remove_file_path(fs, path) == 0;
}

bool fs_directory_remove(const fs_mount_t* mount, const char* path) {
  if(mount == NULL || mount->type != FS_TYPE_FAT32) {
    return false;
  }

  fat32_fs_t* fs = (fat32_fs_t*)&mount->fat32;
  return fat32_remove_directory_path(fs, path) == 0;
}

int fat32_chmod_impl(void* fs_ctx, const char* path, mode_t mode) {
  if(fs_ctx == NULL || path == NULL) {
    return -EINVAL;
  }
  if(fat32_path_is_root(path)) {
    return -EPERM;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  if(mount->type != FS_TYPE_FAT32) {
    return -EINVAL;
  }

  fat32_fs_t* fs = &mount->fat32;

  fat32_dir_entry_info_t info;
  bool ok = fat32_traverse_path(fs, path, &info, false);
  if(!ok && path[0] == '/' && path[1] != '\0') {
    ok = fat32_traverse_path(fs, path + 1, &info, false);
  }
  if(!ok) {
    return -ENOENT;
  }

  uint8_t current_attr = info.raw_entry.attr;
  bool make_read_only = (mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0;
  uint8_t new_attr = current_attr;

  if(make_read_only) {
    new_attr |= FAT32_ATTR_READ_ONLY;
  } else {
    new_attr &= (uint8_t)~FAT32_ATTR_READ_ONLY;
  }

  if(new_attr == current_attr) {
    return 0;
  }

  fat32_dir_entry_metadata_update_t update;
  memset(&update, 0, sizeof(update));
  update.update_attr = true;
  update.attr = new_attr;

  fat32_dir_entry_raw_t updated_entry;
  if(!fat32_apply_metadata_update(fs, &info, &update, &updated_entry)) {
    return -EIO;
  }

  return 0;
}

int fat32_utimens_path(void* fs_ctx, const char* path, const struct timespec times[2]) {
  if(fs_ctx == NULL || path == NULL) {
    return -EINVAL;
  }
  if(fat32_path_is_root(path)) {
    return -EPERM;
  }

  fs_mount_t* mount = (fs_mount_t*)fs_ctx;
  if(mount->type != FS_TYPE_FAT32) {
    return -EINVAL;
  }

  fat32_fs_t* fs = &mount->fat32;
  fat32_dir_entry_info_t info;
  bool ok = fat32_traverse_path(fs, path, &info, false);
  if(!ok && path[0] == '/' && path[1] != '\0') {
    ok = fat32_traverse_path(fs, path + 1, &info, false);
  }
  if(!ok) {
    return -ENOENT;
  }

  return fat32_update_entry_times(fs, &info, times);
}
