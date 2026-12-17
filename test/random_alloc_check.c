// Exercise the normal device open, VFS read and getrandom paths with host memory.
#include <kernel/fs/devfs/devfs.h>
#include <kernel/heap.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/random.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if(!(expr)) { printf("random allocation check failed at line %d\n", __LINE__); abort(); } } while(0)

static char_device_t* devices[2];
static unsigned registered, fail_after, live;

void* kmalloc(size_t size) {
  if(fail_after && --fail_after == 0) { return NULL; }
  void* p = malloc(size);
  CHECK(p);
  ++live;
  return p;
}
void kfree(void* p) {
  CHECK(p && live);
  --live;
  free(p);
}
int char_device_register(char_device_t* device) {
  CHECK(registered < 2);
  devices[registered++] = device;
  return 0;
}
int devfs_device_stat(char_device_t* dev, struct stat* st) {
  (void)dev; (void)st;
  abort();
}

// The injected failure is in allocation, after the writable user range check.
bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t length, bool write) {
  return proc == current && addr && length && write;
}
pml4_walk_result_t pmm_walk_address(phys_addr_t root, virt_addr_t address) {
  (void)root; (void)address;
  static page_map_l4_entry_t l4 = {.present=1,.user=1,.writable=1};
  static page_directory_pointer_entry_t l3 = {.present=1,.user=1,.writable=1};
  static page_directory_entry_t l2 = {.present=1,.user=1,.writable=1};
  static page_table_entry_t l1 = {.present=1,.user=1,.writable=1};
  return (pml4_walk_result_t){&l4, &l3, &l2, &l1};
}
bool proc_user_copy_out(proc_info_p proc, virt_addr_t dest, const void* src, size_t length) {
  (void)proc;
  memcpy((void*)dest, src, length);
  return true;
}
bool proc_user_copy_in(proc_info_p proc, void* dest, virt_addr_t src, size_t length) {
  (void)proc; (void)dest; (void)src; (void)length;
  abort();
}

void check_random_allocations(void) {
  random_initialize();
  CHECK(registered == 2);
  current->user_mode = true;
  uint8_t bytes[32];
  for(unsigned i = 0; i < registered; ++i) {
    char_device_t* dev = devices[i];
    file_t* file = NULL;
    for(unsigned failure = 1; failure <= 2; ++failure) {
      fail_after = failure; // Private handle, then file_create.
      CHECK(dev->open(dev, O_NONBLOCK, &file) == -ENOMEM);
      CHECK(!file && !live && !fail_after);
    }
    CHECK(dev->open(dev, O_NONBLOCK, &file) == 0 && live == 2);
    fail_after = 1;
    CHECK(file_read(file, bytes, sizeof(bytes)) == -ENOMEM && live == 2);
    CHECK(file_read(file, bytes, sizeof(bytes)) == sizeof(bytes) && live == 2);
    file_unref(file);
    CHECK(!live);
  }
  syscall_frame_t frame = {.rdi=(uintptr_t)bytes, .rsi=sizeof(bytes), .rdx=GRND_NONBLOCK};
  fail_after = 1;
  CHECK((int64_t)random_syscall(&frame) == -ENOMEM && !live);
  CHECK(random_syscall(&frame) == sizeof(bytes) && !live);
  current->user_mode = false;
}

void check_interrupted_random_allocation(void) {
  uint8_t bytes[32];
  syscall_frame_t frame = {.rdi=(uintptr_t)bytes, .rsi=sizeof(bytes)};
  current->user_mode = true;
  CHECK((int64_t)random_syscall(&frame) == -EINTR && !live);
  current->user_mode = false;
}
