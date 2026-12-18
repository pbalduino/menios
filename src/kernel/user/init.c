#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boot/limine.h>
#include <kernel/block_device.h>
#include <kernel/partition.h>
#include <kernel/fs/ext2.h>
#include <kernel/console.h>
#include <kernel/heap.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <kernel/fs/vfs/vfs.h>

extern const uint8_t init_elf_start[];
extern const uint8_t init_elf_end[];

static volatile struct limine_kernel_file_request boot_file = { .id = LIMINE_KERNEL_FILE_REQUEST };

static bool boot_file_matches(block_device_t* part) {
  const struct limine_file* file = boot_file.response ? boot_file.response->kernel_file : NULL;
  if(!file || file->media_type != LIMINE_MEDIA_TYPE_GENERIC) { return false; }
  static const uint8_t zero[16];
  if(memcmp(&file->gpt_part_uuid,zero,16)) {
    return !memcmp(part->partition_uuid,&file->gpt_part_uuid,16);
  }
  return file->mbr_disk_id && file->mbr_disk_id == part->parent->mbr_signature &&
         file->partition_index == part->partition_slot;
}

static block_device_t* init_find_root_device(void) {
  block_device_t* boot = NULL;
  for(block_device_t* disk = block_device_first(); disk; disk = block_device_next(disk)) {
    if(disk->parent || strncmp(disk->name, "sata", 4)) { continue; }
    if(!partition_scan(disk)) {
      serial_printf("init: no valid partition table on %s\n", disk->name);
      continue;
    }
    if(!boot || !strcmp(disk->name, "sata0")) { boot = disk; }
  }
  for(block_device_t* part = block_device_first(); part; part = block_device_next(part)) {
    if(part->parent && boot_file_matches(part)) { return part->parent; }
  }
  return boot;
}

static void init_mount_root(void) {
  block_device_t* device = init_find_root_device();
  if(!device) {
    serial_printf("init: no partitioned SATA disk available\n");
    return;
  }
  block_device_t* fat = NULL;
  block_device_t* root = NULL;
  for(block_device_t* part = block_device_first(); part; part = block_device_next(part)) {
    if(part->parent != device) { continue; }
    if(part->partition_kind == PART_EFI || part->partition_kind == PART_FAT) {
      if(!fat || boot_file_matches(part) ||
         (!boot_file_matches(fat) && part->partition_kind == PART_EFI && fat->partition_kind != PART_EFI)) {
        fat = part;
      }
    }
    if(!root && part->partition_kind == PART_LINUX && !ext2_mount_at(part,"/",0)) { root = part; }
  }
  if(fat) {
    device->protected_start = fat->first_sector;
    device->protected_count = fat->block_count;
  }
  if(root) {
    serial_printf("init: mounted ext2 root on %s\n",root->name);
    if(!fat || vfs_mount_fat32_slice(fat,"/boot",0)) { serial_printf("init: boot volume unavailable\n"); }
  } else if(fat && !vfs_mount_fat32_slice(fat,"/",0)) {
    serial_printf("init: mounted FAT32 root on '%s'\n",device->name);
  } else {
    serial_printf("init: no supported root filesystem\n");
  }
}

void user_init_launch(void) {
  size_t code_size = (size_t)(init_elf_end - init_elf_start);
  if(code_size == 0) {
    serial_printf("user_init_launch: init ELF is empty\n");
    return;
  }

  proc_info_p proc = kmalloc(sizeof(proc_info_t));
  if(proc == NULL) {
    serial_printf("user_init_launch: failed to allocate proc_info\n");
    return;
  }
  memset(proc, 0, sizeof(proc_info_t));

  init_mount_root();

  proc_create_init(proc, init_elf_start, code_size);
  proc_set_priority(proc, PROC_PRIO_NORMAL);
  serial_printf("user_init_launch: queued init process pid %u\n", proc->pid);
  proc_execute(proc);

  logk("[init] queued PID %u\n", proc->pid);
}
