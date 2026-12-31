#ifndef MENIOS_INCLUDE_KERNEL_BLOCK_DEVICE_H
#define MENIOS_INCLUDE_KERNEL_BLOCK_DEVICE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <kernel/condvar.h>
#include <kernel/mutex.h>

struct block_device_t;
struct block_io_request_t;
typedef struct block_device_t block_device_t;

typedef struct block_device_ops_t {
  bool (*read_blocks)(block_device_t* device, uint64_t lba, void* buffer, size_t block_count);
  bool (*write_blocks)(block_device_t* device, uint64_t lba, const void* buffer, size_t block_count);
  bool (*flush)(block_device_t* device);
} block_device_ops_t;

struct block_device_t {
  char                 name[32];
  uint32_t             block_size;
  uint64_t             block_count;
  const block_device_ops_t* ops;
  void*                driver_ctx;
  block_device_t*      next;
  block_device_t*      parent;
  uint64_t             first_sector;
  unsigned             references;
  void                 (*release)(block_device_t*); /* hotplug object destructor */
  bool                 read_only; /* medium reports write protection */
  bool                 removed; /* disconnected physical media */
  uint64_t             writeback_errors;
  unsigned             partition_kind;
  unsigned             partition_slot;
  uint32_t             mbr_signature;
  uint8_t              partition_uuid[16];
  uint64_t             protected_start, protected_count; /* physical sectors */
  kmutex_t             queue_lock;
  kcondvar_t           queue_cv;
  struct block_io_request_t* queue_up;
  struct block_io_request_t* queue_down;
  bool                 queue_direction_up;
  bool                 queue_busy;
  uint64_t             queue_last_lba;
  uint64_t             readahead_last_lba;
  uint32_t             readahead_last_count;
};

// Partitions share a cache and durability barrier with their physical device.
static inline block_device_t* block_device_origin(block_device_t* device) {
  return device->parent ? device->parent : device;
}
// Discovery sets this extent before mounting filesystems or starting userspace.
static inline bool block_device_protected(block_device_t* device, uint64_t lba, uint64_t count) {
  if(!device || !count) { return false; }
  block_device_t* disk = block_device_origin(device);
  if(disk->read_only) { return true; }
  if(!disk->protected_count) { return false; }
  if(device->parent) { lba += device->first_sector; }
  uint64_t start = disk->protected_start;
  return lba < start ? count > start - lba : lba - start < disk->protected_count;
}

static inline uint64_t block_device_error_seq(block_device_t* device) {
  return __atomic_load_n(&block_device_origin(device)->writeback_errors, __ATOMIC_ACQUIRE);
}
static inline void block_device_writeback_failed(block_device_t* device) {
  __atomic_add_fetch(&block_device_origin(device)->writeback_errors, 1, __ATOMIC_RELEASE);
}

/* Static boot devices have a permanent lifetime. Removable devices hold one
 * reference for the registry, one per slice, and one per mounted volume. */
static inline void block_device_get(block_device_t* d) {
  if(d && d->release) __atomic_add_fetch(&d->references,1,__ATOMIC_RELAXED);
}
static inline void block_device_put(block_device_t* d) {
  if(d && d->release && !__atomic_sub_fetch(&d->references,1,__ATOMIC_ACQ_REL)) d->release(d);
}

typedef bool (*block_device_iter_t)(block_device_t* device, void* context);

void block_device_system_initialize(void);
bool block_device_register(block_device_t* device);
void block_device_unregister(block_device_t* device);
// Owned result. Release it with block_device_put after use.
block_device_t* block_device_lookup(const char* name);
block_device_t* block_device_first(void);
block_device_t* block_device_next(block_device_t* current);
bool block_device_read(block_device_t* device, uint64_t lba, void* buffer, size_t block_count);
bool block_device_write(block_device_t* device, uint64_t lba, const void* buffer, size_t block_count);
bool block_device_flush(block_device_t* device);

#ifdef __cplusplus
}
#endif

#endif
