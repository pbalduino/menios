#include <kernel/arch/x86_64/uaccess.h>
#include <kernel/allocator_metrics.h>
#include <kernel/object_cache.h>
#include <kernel/fs/procfs/procfs.h>

#include <errno.h>
#include <string.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <time.h>

#include <kernel/block_cache.h>
#include <kernel/console.h>
#include <kernel/file.h>
#include <kernel/fs/core.h>
#include <kernel/fs/devfs/devfs.h>
#include <kernel/heap.h>
#include <kernel/hw.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/kernel.h>
#include <kernel/smp.h>
#include <kernel/netdev.h>
#include <kernel/tsc.h>
#include <kernel/fs/vfs/vfs.h>

#define PROCFS_MAX_NAME 64

typedef bool (*procfs_generate_fn)(char** out_buffer, size_t* out_size);

typedef struct procfs_entry_t {
  const char*        name;
  procfs_generate_fn generate;
} procfs_entry_t;

typedef struct procfs_file_state_t {
  const procfs_entry_t* entry;
  char*  buffer;
  size_t size;
  size_t offset;
  struct timespec atime;
  struct timespec mtime;
  struct timespec ctime;
} procfs_file_state_t;

static bool procfs_generate_netdev(char** out_buffer, size_t* out_size);

static bool procfs_generate_meminfo(char** out_buffer, size_t* out_size);
static bool procfs_generate_devices(char** out_buffer, size_t* out_size);
static bool procfs_generate_cpus(char** out_buffer, size_t* out_size);
static bool procfs_generate_heapinfo(char** out_buffer, size_t* out_size);
static bool procfs_generate_heap_profile(char** out_buffer, size_t* out_size);

static bool procfs_generate_blockcache(char** out_buffer, size_t* out_size);

static bool procfs_load(char** out,size_t* length) {
  char* text = kmalloc(64);
  if(!text) { return false; }
  unsigned values[3];
  uint64_t flags = interrupts_save_disable();
  for(unsigned i=0;i<3;++i) { values[i]=(proc_load_q16[i]*100u+32768)/65536; }
  interrupts_restore(flags);
  *length=vprintk(text,"%u.%02u %u.%02u %u.%02u\n",values[0]/100,values[0]%100,
                  values[1]/100,values[1]%100,values[2]/100,values[2]%100);
  *out=text;
  return true;
}

static bool procfs_processes(char** out,size_t* length) {
  char* text=kmalloc(PROC_MAX*128+1);
  if(!text) { return false; }
  size_t used=0;
  static const char states[]="IRRSSZTXR";
  uint64_t flags=interrupts_save_disable();
  for(size_t i=0;i<PROC_MAX;++i) {
    proc_info_p p=procs[i];
    if(!p || p->group_leader || p->state==PROC_STATE_TERMINATED) { continue; }
    size_t pages=0;
    for(size_t j=0;j<p->user_segment_count;++j) { pages+=p->user_segments[j].pages; }
    char state=p->state<sizeof(states)-1 ? states[p->state] : '?';
    used+=vprintk(text+used,"%u %u %c %lu %lu %s\n",p->pid,p->parent ? p->parent->pid : 0,
                  state,(unsigned long)(p->process_cpu_us/1000000),(unsigned long)pages*4,p->name);
  }
  interrupts_restore(flags);
  *out=text; *length=used;
  return true;
}

static const procfs_entry_t procfs_entries[] = {
  { "mounts", vfs_mount_table },
  { "meminfo", procfs_generate_meminfo },
  { "heapinfo", procfs_generate_heapinfo },
  { "heap_profile", procfs_generate_heap_profile },
  { "devices", procfs_generate_devices },
  { "cpus", procfs_generate_cpus },
  { "netdev", procfs_generate_netdev },
  { "blockcache", procfs_generate_blockcache },
  { "hardware", hardware_snapshot },
  { "loadavg", procfs_load },
  { "processes", procfs_processes },
  { "tls_clock", hardware_tls_clock_snapshot },
};

static size_t procfs_entry_count(void) {
  return sizeof(procfs_entries) / sizeof(procfs_entries[0]);
}

static const procfs_entry_t* procfs_find_entry(const char* path) {
  if(path == NULL) {
    return NULL;
  }
  while(*path == '/') {
    path++;
  }
  if(*path == '\0') {
    return NULL;
  }
  for(size_t i = 0; i < procfs_entry_count(); ++i) {
    if(strcmp(path, procfs_entries[i].name) == 0) {
      return &procfs_entries[i];
    }
  }
  return NULL;
}

static bool procfs_list(void* fs_ctx, const char* path, vfs_dir_iter_t iter, void* context) {
  (void)fs_ctx;
  if(path != NULL && path[0] != '\0' && strcmp(path, "/") != 0) {
    return false;
  }
  for(size_t i = 0; i < procfs_entry_count(); ++i) {
    vfs_dir_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    strncpy(entry.name, procfs_entries[i].name, sizeof(entry.name) - 1);
    entry.name[sizeof(entry.name) - 1] = '\0';
    entry.is_directory = false;
    entry.size = 0;
    if(!iter(&entry, context)) {
      break;
    }
  }
  return true;
}

static bool procfs_generate(const char* path, char** out_buffer, size_t* out_size) {
  const procfs_entry_t* entry = procfs_find_entry(path);
  if(entry == NULL || entry->generate == NULL) {
    return false;
  }
  return entry->generate(out_buffer, out_size);
}

static void procfs_fill_file_info(const procfs_entry_t* entry,
                                  size_t size,
                                  fs_path_info_t* out_info) {
  memset(out_info, 0, sizeof(*out_info));
  out_info->block_size = 4096;
  out_info->inode = entry ? (uint64_t)(entry - procfs_entries + 1) : 0;
  out_info->is_read_only = true;
  out_info->has_mode = true;
  if(entry == NULL) {
    out_info->is_directory = true;
    out_info->mode = S_IFDIR | 0555;
  } else {
    out_info->is_directory = false;
    out_info->size = size;
    out_info->mode = S_IFREG | 0444;
  }
  out_info->has_times = true;
  uint64_t usec = unix_time_us();
  struct timespec now;
  now.tv_sec = (time_t)(usec / 1000000ull);
  now.tv_nsec = (long)((usec % 1000000ull) * 1000ull);
  out_info->atime = now;
  out_info->mtime = now;
  out_info->ctime = now;
}

static bool procfs_stat(void* fs_ctx, const char* path, fs_path_info_t* out_info) {
  (void)fs_ctx;
  if(out_info == NULL || path == NULL) {
    return false;
  }

  if(path[0] == '\0' || strcmp(path, "/") == 0) {
    procfs_fill_file_info(NULL, 0, out_info);
    return true;
  }

  const procfs_entry_t* entry = procfs_find_entry(path);
  if(entry == NULL) {
    return false;
  }

  char* buffer = NULL;
  size_t size = 0;
  if(!entry->generate(&buffer, &size)) {
    return false;
  }
  if(buffer != NULL) {
    kfree(buffer);
  }

  procfs_fill_file_info(entry, size, out_info);
  return true;
}

static bool procfs_read(void* fs_ctx,
                        const char* path,
                        size_t offset,
                        void* buffer,
                        size_t length,
                        size_t* bytes_read) {
  (void)fs_ctx;
  if(buffer == NULL || bytes_read == NULL) {
    return false;
  }
  char* data = NULL;
  size_t size = 0;
  if(!procfs_generate(path, &data, &size)) {
    return false;
  }
  if(offset >= size) {
    *bytes_read = 0;
    kfree(data);
    return true;
  }
  size_t to_copy = length;
  if(offset + to_copy > size) {
    to_copy = size - offset;
  }
  memcpy(buffer, data + offset, to_copy);
  *bytes_read = to_copy;
  kfree(data);
  return true;
}

static bool procfs_read_all(void* fs_ctx, const char* path, void** out_buffer, size_t* out_size) {
  (void)fs_ctx;
  if(out_buffer == NULL || out_size == NULL) {
    return false;
  }
  return procfs_generate(path, (char**)out_buffer, out_size);
}

static int64_t procfs_file_read(file_t* file, void* buffer, size_t length) {
  if(file == NULL || buffer == NULL || length == 0) {
    return -EINVAL;
  }
  procfs_file_state_t* state = (procfs_file_state_t*)file->private_data;
  if(state == NULL || state->buffer == NULL) {
    return -EIO;
  }
  if(state->offset >= state->size) {
    return 0;
  }
  size_t to_copy = length;
  if(state->offset + to_copy > state->size) {
    to_copy = state->size - state->offset;
  }
  memcpy(buffer, state->buffer + state->offset, to_copy);
  state->offset += to_copy;
  if(to_copy > 0) {
    uint64_t usec = unix_time_us();
    state->atime.tv_sec = (time_t)(usec / 1000000ull);
    state->atime.tv_nsec = (long)((usec % 1000000ull) * 1000ull);
  }
  return (int64_t)to_copy;
}

static int procfs_file_close(file_t* file) {
  if(file == NULL) {
    return 0;
  }
  procfs_file_state_t* state = (procfs_file_state_t*)file->private_data;
  if(state != NULL) {
    if(state->buffer != NULL) {
      kfree(state->buffer);
    }
    kfree(state);
    file->private_data = NULL;
  }
  return 0;
}

static int procfs_file_stat(file_t* file, struct stat* out_stat) {
  if(file == NULL || out_stat == NULL) {
    return -EINVAL;
  }
  procfs_file_state_t* state = (procfs_file_state_t*)file->private_data;
  if(state == NULL || state->entry == NULL) {
    return -EINVAL;
  }
  fs_path_info_t info;
  procfs_fill_file_info(state->entry, state->size, &info);
  info.atime = state->atime;
  info.mtime = state->mtime;
  info.ctime = state->ctime;
  fs_path_info_to_stat(&info, out_stat);
  return 0;
}

static const file_ops_t procfs_file_ops = {
  .read = procfs_file_read,
  .write = NULL,
  .close = procfs_file_close,
  .seek = NULL,
  .ioctl = NULL,
  .mmap = NULL,
  .stat = procfs_file_stat,
  .chmod = NULL,
  .utimens = NULL,
};

static int procfs_open(void* fs_ctx, const char* path, int flags, mode_t create_mode, file_t** out_file) {
  (void)fs_ctx;
  if(out_file == NULL) {
    return -EINVAL;
  }
  if((flags & O_ACCMODE) != O_RDONLY) {
    return -EACCES;
  }

  const procfs_entry_t* entry = procfs_find_entry(path);
  if(entry == NULL) {
    return -ENOENT;
  }

  char* buffer = NULL;
  size_t size = 0;
  if(!procfs_generate(path, &buffer, &size)) {
    return -ENOENT;
  }

  procfs_file_state_t* state = kmalloc(sizeof(procfs_file_state_t));
  if(state == NULL) {
    kfree(buffer);
    return -ENOMEM;
  }
  state->entry = entry;
  state->buffer = buffer;
  state->size = size;
  state->offset = 0;
  uint64_t usec = unix_time_us();
  time_t sec = (time_t)(usec / 1000000ull);
  long nsec = (long)((usec % 1000000ull) * 1000ull);
  state->atime.tv_sec = state->mtime.tv_sec = state->ctime.tv_sec = sec;
  state->atime.tv_nsec = state->mtime.tv_nsec = state->ctime.tv_nsec = nsec;

  file_t* handle = file_create(&procfs_file_ops, state, FILE_MODE_READ);
  if(handle == NULL) {
    kfree(buffer);
    kfree(state);
    return -ENOMEM;
  }

  *out_file = handle;
  return 0;
}

static int procfs_unlink(void* fs_ctx, const char* path) {
  (void)fs_ctx;
  (void)path;
  return -EACCES;
}

static bool procfs_write(void* fs_ctx,
                         const char* path,
                         size_t offset,
                         const void* buffer,
                         size_t length,
                         size_t* bytes_written) {
  (void)fs_ctx;
  (void)path;
  (void)offset;
  (void)buffer;
  (void)length;
  (void)bytes_written;
  return false;
}

static bool procfs_write_all(void* fs_ctx, const char* path, const void* buffer, size_t size) {
  (void)fs_ctx;
  (void)path;
  (void)buffer;
  (void)size;
  return false;
}

static void procfs_destroy(void* fs_ctx) {
  (void)fs_ctx;
}

typedef struct {
  char*  buffer;
  size_t length;
  size_t capacity;
  bool   truncated;
} procfs_device_list_ctx_t;

static void procfs_devices_iterate_cb(const char_device_t* device, void* data) {
  procfs_device_list_ctx_t* ctx = (procfs_device_list_ctx_t*)data;
  if(device == NULL || ctx == NULL || ctx->truncated) {
    return;
  }

  char line[128];
  int line_len = vprintk(line, " %u %s\n", MAJOR(device->dev), device->name);
  if(line_len <= 0) {
    return;
  }

  size_t needed = ctx->length + (size_t)line_len;
  if(needed >= ctx->capacity) {
    size_t new_capacity = ctx->capacity * 2;
    while(new_capacity <= needed) {
      new_capacity *= 2;
    }
    char* new_buffer = krealloc(ctx->buffer, new_capacity);
    if(new_buffer == NULL) {
      ctx->truncated = true;
      return;
    }
    ctx->buffer = new_buffer;
    ctx->capacity = new_capacity;
  }

  memcpy(ctx->buffer + ctx->length, line, (size_t)line_len);
  ctx->length += (size_t)line_len;
}

static bool procfs_generate_devices(char** out_buffer, size_t* out_size) {
  if(out_buffer == NULL || out_size == NULL) {
    return false;
  }

  size_t capacity = 256;
  char* buffer = kmalloc(capacity);
  if(buffer == NULL) {
    return false;
  }

  int header_len = vprintk(buffer, "Character devices:\n");
  if(header_len < 0) {
    kfree(buffer);
    return false;
  }

  procfs_device_list_ctx_t ctx = {
    .buffer = buffer,
    .length = (size_t)header_len,
    .capacity = capacity,
    .truncated = false,
  };

  char_device_iterate(procfs_devices_iterate_cb, &ctx);

  if(ctx.truncated) {
    kfree(ctx.buffer);
    return false;
  }

  *out_buffer = ctx.buffer;
  *out_size = ctx.length;
  return true;
}

static const vfs_fs_driver_t procfs_driver = {
  .name = "procfs",
  .list = procfs_list,
  .read = procfs_read,
  .read_all = procfs_read_all,
  .write = procfs_write,
  .write_all = procfs_write_all,
  .create_file = NULL,
  .truncate_file = NULL,
  .stat = procfs_stat,
  .open = procfs_open,
  .unlink = procfs_unlink,
  .mkdir = NULL,
  .rmdir = NULL,
  .rename = NULL,
  .mknod = NULL,
  .chmod = NULL,
  .utimens = NULL,
  .destroy = procfs_destroy,
};

static bool procfs_generate_meminfo(char** out_buffer, size_t* out_size) {
  if(out_buffer == NULL || out_size == NULL) {
    return false;
  }

  pmm_stats_t stats;
  pmm_get_stats(&stats);

  uint64_t usable_bytes = (uint64_t)stats.usable_pages * PAGE_SIZE;
  uint64_t free_bytes = (uint64_t)stats.free_pages * PAGE_SIZE;
  uint64_t used_bytes = usable_bytes - free_bytes;

  struct vm_image_stats image;
  vm_image_stats_read(&image);
  uint64_t recovered = 0, unmatched = 0;
#ifdef MENIOS_KERNEL
  x86_user_fault_counts(&recovered, &unmatched);
#endif
  char* buffer = kmalloc(512);
  if(buffer == NULL) {
    return false;
  }

  int written = vprintk(buffer,
                        "usable_bytes: %llu\n"
                        "free_bytes: %llu\n"
                        "used_bytes: %llu\n"
                        "usable_pages: %zu\n"
                        "free_pages: %zu\n"
                        "image_shared_frames: %zu\nimage_shared_mappings: %zu\nimage_private_pages: %zu\n"
                        "user_copy_recoveries: %lu\nunmatched_kernel_faults: %lu\n",
                        (unsigned long long)usable_bytes,
                        (unsigned long long)free_bytes,
                        (unsigned long long)used_bytes,
                        stats.usable_pages,
                        stats.free_pages, image.frames, image.mappings, image.private_pages, recovered, unmatched);
  if(written < 0 || written >= 512) {
    kfree(buffer);
    return false;
  }

  *out_buffer = buffer;
  *out_size = (size_t)written;
  return true;
}

static bool procfs_append(char* buffer, size_t capacity, size_t* used, const char* format, ...) {
  va_list args;
  va_start(args, format);
  int written = vsnprintk(buffer + *used, capacity - *used, format, args);
  va_end(args);
  if(written < 0 || (size_t)written >= capacity - *used) {
    return false;
  }
  *used += (size_t)written;
  return true;
}

static bool procfs_generate_cpus(char** out_buffer, size_t* out_size) {
  static const char* const states[] = {"offline", "starting", "online", "failed"};
  size_t count = smp_cpu_count();
  if(count > (SIZE_MAX - 64) / 160) { return false; }
  size_t capacity = 64 + count * 160;
  char* buffer = kmalloc(capacity);
  if(!buffer) { return false; }
  size_t used = 0;
  bool ok = procfs_append(buffer, capacity, &used, "cpu apic state ipis callbacks dispatches steals\n");
  for(size_t i = 0; ok && i < count; ++i) {
    struct smp_cpu* cpu = smp_cpu_at(i);
    enum cpu_state state = __atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE);
    ok = procfs_append(buffer, capacity, &used, "%zu %u %s %lu %lu %lu %lu\n",
                       i, cpu->apic_id, states[state],
                       __atomic_load_n(&cpu->ipi_count, __ATOMIC_RELAXED),
                       __atomic_load_n(&cpu->calls_completed, __ATOMIC_RELAXED),
                       __atomic_load_n(&cpu->dispatches, __ATOMIC_RELAXED),
                       __atomic_load_n(&cpu->steals, __ATOMIC_RELAXED));
  }
  if(!ok) { kfree(buffer); return false; }
  *out_buffer = buffer;
  *out_size = used;
  return true;
}


static bool procfs_generate_netdev(char** out_buffer, size_t* out_size) {
  const size_t capacity = 4096;
  char* buffer = kmalloc(capacity);
  if(buffer == NULL) {
    return false;
  }
  size_t used = 0;
  bool ok = procfs_append(buffer, capacity, &used,
    "interface mac running link tx_packets tx_bytes tx_errors tx_dropped tx_busy "
    "rx_packets rx_bytes rx_errors rx_dropped rx_overruns interrupts link_changes resets\n");
  for(size_t i = 0; ok && i < netdev_count(); i++) {
    netdev_t* dev = netdev_get(i);
    uint64_t flags = netdev_lock(dev);
    const netdev_stats_t* stats = &dev->stats;
    ok = procfs_append(buffer, capacity, &used,
      "%s %02x:%02x:%02x:%02x:%02x:%02x %s %s "
      "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
      dev->name, dev->mac[0], dev->mac[1], dev->mac[2], dev->mac[3], dev->mac[4], dev->mac[5],
      dev->running ? "yes" : "no", dev->link_up ? "up" : "down",
      (unsigned long long)stats->tx_packets, (unsigned long long)stats->tx_bytes,
      (unsigned long long)stats->tx_errors, (unsigned long long)stats->tx_dropped,
      (unsigned long long)stats->tx_busy, (unsigned long long)stats->rx_packets,
      (unsigned long long)stats->rx_bytes, (unsigned long long)stats->rx_errors,
      (unsigned long long)stats->rx_dropped, (unsigned long long)stats->rx_overruns,
      (unsigned long long)stats->interrupts, (unsigned long long)stats->link_changes,
      (unsigned long long)stats->resets);
    netdev_unlock(dev, flags);
  }
  if(!ok) {
    kfree(buffer);
    return false;
  }
  *out_buffer = buffer;
  *out_size = used;
  return true;
}

static bool procfs_generate_blockcache(char** out_buffer, size_t* out_size) {
  block_cache_stats_t s = block_cache_get_stats();
  char* buffer = kmalloc(320);
  if(!buffer) { return false; }
  size_t used = 0;
  if(!procfs_append(buffer, 320, &used,
                    "hits: %llu\nmisses: %llu\nevictions: %llu\nwritebacks: %llu\n"
                    "write_errors: %llu\ndirty_buffers: %zu\npool_bytes: %zu\n",
                    s.hits, s.misses, s.evictions, s.writebacks, s.write_errors,
                    s.dirty_buffers, s.pool_bytes)) {
    kfree(buffer);
    return false;
  }
  *out_buffer = buffer;
  *out_size = used;
  return true;
}

static bool procfs_generate_heapinfo(char** out_buffer, size_t* out_size) {
  heap_stats_t stats = heap_get_stats();
  heap_diagnostics_t diagnostics = heap_get_diagnostics();
  const size_t capacity = 1024;
  char* buffer = kmalloc(capacity);
  if(buffer == NULL) {
    return false;
  }
  size_t used = 0;
  if(!procfs_append(buffer, capacity, &used,
                    "total_bytes: %llu\nfree_bytes: %llu\nused_bytes: %llu\nregions: %llu\n"
                    "reserved_bytes: %llu\ncommitted_bytes: %llu\nreleased_pages: %llu\n"
                    "slab_pages: %zu\nslab_live: %zu\nslab_used_bytes: %zu\nslab_capacity: %zu\n"
                    "invalid_frees: %llu\ndouble_frees: %llu\ninvalid_reallocs: %llu\n"
                    "last_kind: %u\nlast_pointer: %lx\nlast_caller: %lx\n",
                    (unsigned long long)stats.total_bytes, (unsigned long long)stats.free_bytes,
                    (unsigned long long)stats.used_bytes, (unsigned long long)stats.region_count,
                    (unsigned long long)stats.reserved_bytes, (unsigned long long)stats.committed_bytes,
                    (unsigned long long)stats.released_pages,
                    stats.slab_pages, stats.slab_live, stats.slab_used_bytes, stats.slab_capacity,
                    (unsigned long long)diagnostics.invalid_frees, (unsigned long long)diagnostics.double_frees,
                    (unsigned long long)diagnostics.invalid_reallocs, (unsigned)diagnostics.last_kind,
                    (unsigned long)diagnostics.last_pointer, (unsigned long)diagnostics.last_caller)) {
    kfree(buffer);
    return false;
  }
  *out_buffer = buffer;
  *out_size = used;
  return true;
}

#ifdef MENIOS_ALLOC_PROFILE
static bool procfs_allocator_metrics(char* buffer, size_t capacity, size_t* used) {
  heap_metrics_t h;
  pmm_metrics_t p;
  heap_metrics_snapshot(&h);
  pmm_metrics_snapshot(&p, 1, UINT64_MAX);
  if(!procfs_append(buffer, capacity, used,
      "heap_allocs: %lu\nheap_frees: %lu\nheap_reallocs: %lu\nheap_failures: %lu\n"
      "heap_grows: %lu\nheap_retires: %lu\nlive_requested: %lu\npeak_requested: %lu\n"
      "peak_block_bytes: %lu\npeak_committed: %lu\nfree_blocks: %lu\nlargest_free: %lu\n"
      "pmm_failures: %lu\npmm_free_pages: %lu\npmm_largest_run: %lu\npmm_limited: %lu\n",
      h.allocs, h.frees, h.reallocs, h.failures, h.grows, h.retires, h.live_requested,
      h.peak_requested, h.peak_block_bytes, h.peak_committed, h.free_blocks, h.largest_free,
      p.failures, p.free_pages, p.largest_run, p.limited_requests)) return false;
#ifdef MENIOS_VM_REGION_CACHE
  object_cache_stats_t vm;
  vm_region_cache_snapshot(&vm);
  if(!procfs_append(buffer, capacity, used,
      "vm_object_size: %zu\nvm_cache_pages: %zu\nvm_cache_live: %zu\nvm_cache_peak: %zu\n"
      "vm_cache_slots: %zu\nvm_cache_failures: %lu\nvm_cache_invalid_frees: %lu\n",
      vm.size, vm.pages, vm.live, vm.peak_live, vm.capacity, vm.failures, vm.invalid_frees)) return false;
#endif
  const struct { const char* name; const alloc_quantiles_t* data; } rows[] = {
    {"heap_scan", &h.scan}, {"heap_alloc_ticks", &h.alloc_ticks}, {"heap_free_ticks", &h.free_ticks},
    {"heap_wait_ticks", &h.wait_ticks}, {"heap_irq_ticks", &h.irq_ticks},
    {"pmm_pages", &p.pages}, {"pmm_alignment", &p.alignment}, {"pmm_words", &p.words},
    {"pmm_bits", &p.bits}, {"pmm_alloc_ticks", &p.ticks}, {"pmm_free_ticks", &p.free_ticks}
  };
  for(size_t i = 0; i < sizeof(rows)/sizeof(rows[0]); ++i) {
    const alloc_quantiles_t* q = rows[i].data;
    if(!procfs_append(buffer, capacity, used, "%s: %lu %lu %lu %lu %lu\n",
        rows[i].name, q->samples, q->p50, q->p95, q->p99, q->maximum)) return false;
  }
  return true;
}
#endif

static bool procfs_generate_heap_profile(char** out_buffer, size_t* out_size) {
  menios_alloc_profile_t summary;
  if(heap_profile_snapshot(&summary, NULL, 0) < 0) {
    return false;
  }
  size_t count = summary.enabled ? MENIOS_PROFILE_CAPACITY : 0;
  size_t capacity = 4096 + count * 100;
  char* buffer = kmalloc(capacity);
  menios_alloc_record_t* records = count ? kmalloc(count * sizeof(*records)) : NULL;
  if(buffer == NULL || (count && records == NULL)) {
    kfree(buffer);
    kfree(records);
    return false;
  }
  int copied = heap_profile_snapshot(&summary, records, count);
  size_t used = 0;
  bool ok = copied >= 0 && procfs_append(buffer, capacity, &used,
    "enabled: %u\ncapacity: %llu\ntracked_live_allocations: %llu\ntracked_live_bytes: %llu\n"
    "peak_tracked_bytes: %llu\nallocation_events: %llu\nfree_events: %llu\ndropped_records: %llu\n",
    (unsigned)summary.enabled, (unsigned long long)summary.capacity,
    (unsigned long long)summary.tracked_live_allocations, (unsigned long long)summary.tracked_live_bytes,
    (unsigned long long)summary.peak_tracked_bytes, (unsigned long long)summary.allocation_events,
    (unsigned long long)summary.free_events, (unsigned long long)summary.dropped_records);
  for(size_t i = 0; ok && i < MENIOS_PROFILE_BUCKETS; i++) {
    ok = procfs_append(buffer, capacity, &used, "size_bucket_%u: %llu\n",
                      (unsigned)i, (unsigned long long)summary.size_histogram[i]);
  }
#ifdef MENIOS_ALLOC_PROFILE
  if(ok) ok = procfs_allocator_metrics(buffer, capacity, &used);
#endif
  if(ok) {
    ok = procfs_append(buffer, capacity, &used, "pointer caller requested_bytes sequence\n");
  }
  for(int i = 0; ok && i < copied; i++) {
    ok = procfs_append(buffer, capacity, &used, "%lx %lx %llu %llu\n",
                      (unsigned long)records[i].pointer, (unsigned long)records[i].caller,
                      (unsigned long long)records[i].requested_bytes, (unsigned long long)records[i].sequence);
  }
  kfree(records);
  if(!ok) {
    kfree(buffer);
    return false;
  }
  *out_buffer = buffer;
  *out_size = used;
  return true;
}

bool procfs_mount(void) {
  return vfs_mount("/proc", &procfs_driver, NULL, true);
}
