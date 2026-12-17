#include <kernel/fs/tmpfs/tmpfs.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <time.h>

#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

#include <kernel/heap.h>
#include <kernel/fs/devfs/devfs.h>
#include <kernel/mutex.h>
#include <kernel/file.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>

typedef struct tmpfs_node_t {
  char               name[128];
  uint8_t*           data;
  size_t             size;
  size_t             capacity;
  struct tmpfs_node_t* next;
  bool               deleted;
  uint32_t           refcount;
  mode_t             mode;
  struct timespec    atime;
  struct timespec    mtime;
  struct timespec    ctime;
  bool               is_char_device;
  dev_t              rdev;
  char_device_t*     char_device;
} tmpfs_node_t;

typedef struct tmpfs_ctx_t {
  kmutex_t      lock;
  tmpfs_node_t* head;
} tmpfs_ctx_t;

typedef struct tmpfs_file_state_t {
  tmpfs_ctx_t*  ctx;
  tmpfs_node_t* node;
  size_t        offset;
  int           flags;
} tmpfs_file_state_t;

static struct timespec tmpfs_current_time(void) {
  uint64_t now_us = unix_time_us();
  struct timespec ts;
  ts.tv_sec = (time_t)(now_us / 1000000ull);
  ts.tv_nsec = (long)((now_us % 1000000ull) * 1000ull);
  return ts;
}

static tmpfs_node_t* tmpfs_find_node(tmpfs_ctx_t* ctx, const char* name) {
  tmpfs_node_t* node = ctx->head;
  while(node != NULL) {
    if(strcmp(node->name, name) == 0) {
      return node;
    }
    node = node->next;
  }
  return NULL;
}

static void tmpfs_detach_node(tmpfs_ctx_t* ctx, tmpfs_node_t* target) {
  tmpfs_node_t* prev = NULL;
  tmpfs_node_t* node = ctx->head;
  while(node != NULL) {
    if(node == target) {
      break;
    }
    prev = node;
    node = node->next;
  }
  if(node == NULL) {
    return;
  }
  if(prev != NULL) {
    prev->next = node->next;
  } else {
    ctx->head = node->next;
  }
  if(node->data != NULL) {
    kfree(node->data);
  }
  kfree(node);
}

static tmpfs_node_t* tmpfs_create_node(tmpfs_ctx_t* ctx, const char* name, mode_t mode) {
  tmpfs_node_t* node = kmalloc(sizeof(tmpfs_node_t));
  if(node == NULL) {
    return NULL;
  }
  memset(node, 0, sizeof(*node));
  strncpy(node->name, name, sizeof(node->name) - 1);
  node->name[sizeof(node->name) - 1] = '\0';
  node->data = NULL;
  node->size = 0;
  node->capacity = 0;
  node->deleted = false;
  node->refcount = 0;
  node->mode = mode;
  node->is_char_device = S_ISCHR(mode);
  node->rdev = 0;
  node->char_device = NULL;
  struct timespec now = tmpfs_current_time();
  node->atime = now;
  node->mtime = now;
  node->ctime = now;
  node->next = ctx->head;
  ctx->head = node;
  return node;
}

static bool tmpfs_list(void* fs_ctx, const char* path, vfs_dir_iter_t iter, void* context) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path != NULL && path[0] != '\0' && strcmp(path, "/") != 0) {
    return false;
  }

  kmutex_lock(&ctx->lock);
  for(tmpfs_node_t* node = ctx->head; node != NULL; node = node->next) {
    if(node->deleted) {
      continue;
    }
    vfs_dir_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    strncpy(entry.name, node->name, sizeof(entry.name) - 1);
    entry.name[sizeof(entry.name) - 1] = '\0';
    entry.is_directory = false;
    entry.size = (uint32_t)node->size;
    if(!iter(&entry, context)) {
      break;
    }
  }
  kmutex_unlock(&ctx->lock);
  return true;
}

static bool tmpfs_read(void* fs_ctx,
                       const char* path,
                       size_t offset,
                       void* buffer,
                       size_t length,
                       size_t* bytes_read) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(buffer == NULL || bytes_read == NULL) {
    return false;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted || node->is_char_device) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  if(offset >= node->size) {
    *bytes_read = 0;
    kmutex_unlock(&ctx->lock);
    return true;
  }

  size_t available = node->size - offset;
  size_t to_copy = (length < available) ? length : available;
  memcpy(buffer, node->data + offset, to_copy);
  *bytes_read = to_copy;
  if(to_copy > 0) {
    node->atime = tmpfs_current_time();
  }
  kmutex_unlock(&ctx->lock);
  return true;
}

static bool tmpfs_read_all(void* fs_ctx, const char* path, void** out_buffer, size_t* out_size) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(out_buffer == NULL || out_size == NULL) {
    return false;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted || node->is_char_device) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  void* copy = kmalloc(node->size);
  if(copy == NULL) {
    kmutex_unlock(&ctx->lock);
    return false;
  }
  memcpy(copy, node->data, node->size);
  *out_buffer = copy;
  *out_size = node->size;
  if(node->size > 0) {
    node->atime = tmpfs_current_time();
  }
  kmutex_unlock(&ctx->lock);
  return true;
}

static bool tmpfs_reserve(tmpfs_node_t* node, size_t required) {
  if(required <= node->capacity) {
    return true;
  }

  size_t capacity = node->capacity ? node->capacity : 256;
  while(capacity < required) {
    if(capacity > INT64_MAX / 2) {
      capacity = required;
      break;
    }
    capacity *= 2;
  }
  uint8_t* data = krealloc(node->data, capacity);
  if(data == NULL) {
    return false;
  }
  node->data = data;
  node->capacity = capacity;
  return true;
}

// The caller holds the mount lock until the new contents and size are visible.
static int64_t tmpfs_write_at_locked(tmpfs_node_t* node, size_t offset,
                                     const void* buffer, size_t length) {
  if(length == 0) { return 0; }
  if(offset > INT64_MAX || length > (size_t)INT64_MAX - offset) { return -EFBIG; }
  size_t end = offset + length;
  if(!tmpfs_reserve(node, end)) { return -ENOMEM; }

  if(offset > node->size) {
    memset(node->data + node->size, 0, offset - node->size);
  }
  memcpy(node->data + offset, buffer, length);
  if(end > node->size) { node->size = end; }
  struct timespec now = tmpfs_current_time();
  node->mtime = now;
  node->ctime = now;
  node->atime = now;
  return (int64_t)length;
}

static bool tmpfs_driver_write(void* fs_ctx,
                                const char* path,
                                size_t offset,
                                const void* buffer,
                                size_t length,
                                size_t* bytes_written) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(buffer == NULL) {
    return false;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted || node->is_char_device) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  if(offset > node->size) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  int64_t written = tmpfs_write_at_locked(node, offset, buffer, length);
  if(written >= 0 && bytes_written) { *bytes_written = (size_t)written; }
  kmutex_unlock(&ctx->lock);
  return written >= 0;
}

static bool tmpfs_driver_write_all(void* fs_ctx, const char* path, const void* buffer, size_t size) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(buffer == NULL) {
    return false;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  if(size > INT64_MAX || !tmpfs_reserve(node, size)) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  if(size) { memcpy(node->data, buffer, size); }
  node->size = size;
  struct timespec now = tmpfs_current_time();
  node->mtime = now;
  node->ctime = now;
  node->atime = now;
  kmutex_unlock(&ctx->lock);
  return true;
}

static bool tmpfs_stat_path(void* fs_ctx, const char* path, fs_path_info_t* out_info) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path == NULL || out_info == NULL) {
    return false;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }
  if(*name == '\0') {
    return false;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted) {
    kmutex_unlock(&ctx->lock);
    return false;
  }

  memset(out_info, 0, sizeof(*out_info));
  out_info->is_directory = false;
  out_info->block_size = 4096;
  out_info->inode = (uint64_t)(uintptr_t)node;
  out_info->has_mode = true;
  out_info->mode = node->mode;
  out_info->has_times = true;
  out_info->atime = node->atime;
  out_info->mtime = node->mtime;
  out_info->ctime = node->ctime;
  if(node->is_char_device) {
    out_info->size = 0;
    out_info->is_read_only = (node->char_device == NULL) ? true : ((node->char_device->access_mode & FILE_MODE_WRITE) == 0);
    out_info->has_rdev = true;
    out_info->rdev = node->rdev;
  } else {
    out_info->size = node->size;
    out_info->is_read_only = false;
    out_info->has_rdev = false;
    out_info->rdev = 0;
  }
  kmutex_unlock(&ctx->lock);
  return true;
}

static int tmpfs_chmod(void* fs_ctx, const char* path, mode_t mode) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path == NULL) {
    return -EINVAL;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }
  if(*name == '\0') {
    return -EINVAL;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }

  mode_t preserved_type = node->mode & S_IFMT;
  node->mode = preserved_type | (mode & ~S_IFMT);
  node->ctime = tmpfs_current_time();
  kmutex_unlock(&ctx->lock);
  return 0;
}

static int tmpfs_utimens(void* fs_ctx, const char* path, const struct timespec times[2]) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path == NULL) {
    return -EINVAL;
  }

  struct timespec new_atime;
  struct timespec new_mtime;
  if(times != NULL) {
    new_atime = times[0];
    new_mtime = times[1];
  } else {
    struct timespec now = tmpfs_current_time();
    new_atime = now;
    new_mtime = now;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }
  if(*name == '\0') {
    return -EINVAL;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL || node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }

  node->atime = new_atime;
  node->mtime = new_mtime;
  node->ctime = tmpfs_current_time();
  kmutex_unlock(&ctx->lock);
  return 0;
}

static int tmpfs_close(file_t* file) {
  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL) {
    return 0;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  if(node != NULL) {
    if(node->refcount > 0) {
      node->refcount--;
    }
    if(node->refcount == 0 && node->deleted) {
      tmpfs_detach_node(ctx, node);
    }
  }
  kmutex_unlock(&ctx->lock);

  kfree(state);
  file->private_data = NULL;
  return 0;
}

static int tmpfs_stat_impl(file_t* file, struct stat* out_stat) {
  if(file == NULL || out_stat == NULL) {
    return -EINVAL;
  }

  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL || state->node == NULL) {
    return -EIO;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  if(node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }

  memset(out_stat, 0, sizeof(*out_stat));
  out_stat->st_mode = node->mode;
  out_stat->st_nlink = 1;
  out_stat->st_size = (off_t)node->size;
  out_stat->st_blksize = 4096;
  out_stat->st_blocks = (blkcnt_t)((node->size + 511ull) / 512ull);
  out_stat->st_ino = (ino_t)(uintptr_t)node;
  if(node->is_char_device) {
    out_stat->st_mode = (out_stat->st_mode & ~S_IFMT) | S_IFCHR;
    out_stat->st_size = 0;
    out_stat->st_blocks = 0;
    out_stat->st_rdev = node->rdev;
  } else {
    out_stat->st_rdev = 0;
  }
  out_stat->st_atime = (time_t)node->atime.tv_sec;
  out_stat->st_mtime = (time_t)node->mtime.tv_sec;
  out_stat->st_ctime = (time_t)node->ctime.tv_sec;
  kmutex_unlock(&ctx->lock);
  return 0;
}

static int tmpfs_file_chmod_impl(file_t* file, mode_t mode) {
  if(file == NULL) {
    return -EINVAL;
  }

  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL || state->node == NULL) {
    return -EIO;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  if(node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }

  mode_t preserved_type = node->mode & S_IFMT;
  node->mode = preserved_type | (mode & ~S_IFMT);
  node->ctime = tmpfs_current_time();
  kmutex_unlock(&ctx->lock);
  return 0;
}

static int tmpfs_file_utimens_impl(file_t* file, const struct timespec times[2]) {
  if(file == NULL) {
    return -EINVAL;
  }

  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL || state->node == NULL) {
    return -EIO;
  }

  struct timespec new_atime;
  struct timespec new_mtime;
  if(times != NULL) {
    new_atime = times[0];
    new_mtime = times[1];
  } else {
    struct timespec now = tmpfs_current_time();
    new_atime = now;
    new_mtime = now;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  if(node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }

  node->atime = new_atime;
  node->mtime = new_mtime;
  node->ctime = tmpfs_current_time();
  kmutex_unlock(&ctx->lock);
  return 0;
}

static int64_t tmpfs_read_impl(file_t* file, void* buffer, size_t length) {
  if(file == NULL || buffer == NULL) {
    return -EINVAL;
  }

  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL || state->node == NULL) {
    return -EIO;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  if(node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }
  if(node->is_char_device) {
    kmutex_unlock(&ctx->lock);
    return -ENOTTY;
  }

  if(state->offset >= node->size) {
    kmutex_unlock(&ctx->lock);
    return 0;
  }

  size_t available = node->size - state->offset;
  size_t to_copy = (length < available) ? length : available;
  memcpy(buffer, node->data + state->offset, to_copy);
  state->offset += to_copy;
  if(to_copy > 0) {
    node->atime = tmpfs_current_time();
  }
  kmutex_unlock(&ctx->lock);
  return (int64_t)to_copy;
}

static int64_t tmpfs_read_impl_at(file_t* file, void* buffer, size_t length, size_t offset) {
  if(file == NULL || file->private_data == NULL) {
    return -EINVAL;
  }
  tmpfs_file_state_t state = *(tmpfs_file_state_t*)file->private_data;
  state.offset = offset;
  file_t view = *file;
  view.private_data = &state;
  return tmpfs_read_impl(&view, buffer, length);
}

static int64_t tmpfs_write_impl(file_t* file, const void* buffer, size_t length) {
  if(file == NULL || buffer == NULL) {
    return -EINVAL;
  }

  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL || state->node == NULL) {
    return -EIO;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  if(node->deleted) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }
  if(node->is_char_device) {
    kmutex_unlock(&ctx->lock);
    return -ENOTTY;
  }

  size_t offset = (state->flags & O_APPEND) ? node->size : state->offset;
  int64_t written = tmpfs_write_at_locked(node, offset, buffer, length);
  if(written > 0) { state->offset = offset + (size_t)written; }
  kmutex_unlock(&ctx->lock);
  return written;
}

static int64_t tmpfs_seek_impl(file_t* file, int64_t offset, int whence) {
  tmpfs_file_state_t* state = (tmpfs_file_state_t*)file->private_data;
  if(state == NULL || state->node == NULL) {
    return -EINVAL;
  }

  tmpfs_ctx_t* ctx = state->ctx;
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = state->node;
  size_t base = 0;
  switch(whence) {
    case SEEK_SET:
      base = 0;
      break;
    case SEEK_CUR:
      base = state->offset;
      break;
    case SEEK_END:
      base = node->size;
      break;
    default:
      kmutex_unlock(&ctx->lock);
      return -EINVAL;
  }

  if(offset > INT64_MAX - (int64_t)base) {
    kmutex_unlock(&ctx->lock);
    return -EOVERFLOW;
  }
  int64_t new_pos = (int64_t)base + offset;
  if(new_pos < 0) {
    kmutex_unlock(&ctx->lock);
    return -EINVAL;
  }
  state->offset = (size_t)new_pos;
  kmutex_unlock(&ctx->lock);
  return new_pos;
}

static const file_ops_t tmpfs_file_ops = {
  .read = tmpfs_read_impl,
  .read_at = tmpfs_read_impl_at,
  .write = tmpfs_write_impl,
  .close = tmpfs_close,
  .seek = tmpfs_seek_impl,
  .ioctl = NULL,
  .mmap = NULL,
  .stat = tmpfs_stat_impl,
  .chmod = tmpfs_file_chmod_impl,
  .utimens = tmpfs_file_utimens_impl,
};

static uint32_t tmpfs_requested_mode(int flags) {
  switch(flags & 0x3) {
    case O_WRONLY:
      return FILE_MODE_WRITE;
    case O_RDWR:
      return FILE_MODE_READ | FILE_MODE_WRITE;
    default:
      return FILE_MODE_READ;
  }
}

static int tmpfs_mknod(void* fs_ctx, const char* path, mode_t mode, dev_t dev) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path == NULL) {
    return -EINVAL;
  }

  if(!S_ISCHR(mode)) {
    return -EINVAL;
  }

  char_device_t* device = char_device_lookup(dev);
  if(device == NULL || device->open == NULL) {
    return -ENODEV;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }
  if(*name == '\0') {
    return -EINVAL;
  }
  for(const char* it = name; *it != '\0'; ++it) {
    if(*it == '/') {
      return -EINVAL;
    }
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* existing = tmpfs_find_node(ctx, name);
  if(existing != NULL) {
    if(existing->deleted && existing->refcount == 0) {
      tmpfs_detach_node(ctx, existing);
    } else {
      kmutex_unlock(&ctx->lock);
      return existing->deleted ? -EBUSY : -EEXIST;
    }
  }

  mode_t final_mode = (mode & 07777) | S_IFCHR;
  tmpfs_node_t* node = tmpfs_create_node(ctx, name, final_mode);
  if(node == NULL) {
    kmutex_unlock(&ctx->lock);
    return -ENOMEM;
  }
  node->is_char_device = true;
  node->char_device = device;
  node->rdev = dev;
  node->size = 0;
  node->capacity = 0;
  kmutex_unlock(&ctx->lock);
  return 0;
}

static int tmpfs_open(void* fs_ctx, const char* path, int flags, mode_t create_mode, file_t** out_file) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path == NULL || out_file == NULL) {
    return -EINVAL;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }
  if(name[0] == '\0') {
    serial_printf("tmpfs_open: reject path '%s' (empty)\n", path);
    return -ENOSYS;
  }
  for(const char* it = name; *it != '\0'; ++it) {
    if(*it == '/') {
      serial_printf("tmpfs_open: reject path '%s' (nested segment)\n", path);
      return -ENOSYS;
    }
  }

  bool create = (flags & O_CREAT) != 0;
  bool exclusive = (flags & O_EXCL) != 0;
  bool trunc = (flags & O_TRUNC) != 0;
  uint32_t requested_modes = tmpfs_requested_mode(flags);

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL) {
    if(!create) {
      serial_printf("tmpfs_open: '%s' not found\n", name);
      kmutex_unlock(&ctx->lock);
      return -ENOENT;
    }
    node = tmpfs_create_node(ctx, name, S_IFREG | 0644);
    if(node == NULL) {
      serial_printf("tmpfs_open: '%s' allocation failed\n", name);
      kmutex_unlock(&ctx->lock);
      return -ENOMEM;
    }
    serial_printf("tmpfs_open: created '%s'\n", name);
  } else {
    if(S_ISCHR(node->mode)) {
      if(create && exclusive) {
        kmutex_unlock(&ctx->lock);
        return -EEXIST;
      }
      if(trunc) {
        kmutex_unlock(&ctx->lock);
        return -EINVAL;
      }
      char_device_t* device = node->char_device;
      if(device == NULL) {
        kmutex_unlock(&ctx->lock);
        return -ENODEV;
      }
      if((device->access_mode & requested_modes) != requested_modes) {
        kmutex_unlock(&ctx->lock);
        return -EACCES;
      }
      node->atime = tmpfs_current_time();
      kmutex_unlock(&ctx->lock);
      file_t* device_file = NULL;
      int rc = device->open(device, flags, &device_file);
      if(rc != 0) {
        return rc;
      }
      *out_file = device_file;
      return 0;
    }
    if(create && exclusive) {
      serial_printf("tmpfs_open: '%s' exists with O_EXCL\n", name);
      kmutex_unlock(&ctx->lock);
      return -EEXIST;
    }
    if(trunc) {
      if(node->data != NULL) {
        kfree(node->data);
        node->data = NULL;
      }
      node->size = 0;
      node->capacity = 0;
      struct timespec now = tmpfs_current_time();
      node->mtime = now;
      node->ctime = now;
    }
    node->deleted = false;
  }

  node->refcount++;
  kmutex_unlock(&ctx->lock);

  tmpfs_file_state_t* state = kmalloc(sizeof(tmpfs_file_state_t));
  if(state == NULL) {
    kmutex_lock(&ctx->lock);
    node->refcount--;
    kmutex_unlock(&ctx->lock);
    return -ENOMEM;
  }

  state->ctx = ctx;
  state->node = node;
  state->flags = flags;
  state->offset = ((flags & O_APPEND) != 0) ? node->size : 0;

  uint32_t mode = requested_modes;
  file_t* file = file_create(&tmpfs_file_ops, state, mode);
  if(file == NULL) {
    kmutex_lock(&ctx->lock);
    node->refcount--;
    if(node->refcount == 0 && node->deleted) {
      tmpfs_detach_node(ctx, node);
    }
    kmutex_unlock(&ctx->lock);
    kfree(state);
    serial_printf("tmpfs_open: file_create failed for '%s'\n", name);
    return -ENOMEM;
  }

  serial_printf("tmpfs_open: opened '%s' flags=0x%x\n", name, flags);
  *out_file = file;
  return 0;
}

static int tmpfs_unlink(void* fs_ctx, const char* path) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(path == NULL) {
    return -EINVAL;
  }

  const char* name = path;
  while(*name == '/') {
    name++;
  }

  kmutex_lock(&ctx->lock);
  tmpfs_node_t* node = tmpfs_find_node(ctx, name);
  if(node == NULL) {
    kmutex_unlock(&ctx->lock);
    return -ENOENT;
  }

  if(node->refcount > 0) {
    node->deleted = true;
    kmutex_unlock(&ctx->lock);
    return 0;
  }

  tmpfs_detach_node(ctx, node);
  kmutex_unlock(&ctx->lock);
  return 0;
}

static void tmpfs_destroy(void* fs_ctx) {
  tmpfs_ctx_t* ctx = (tmpfs_ctx_t*)fs_ctx;
  if(ctx == NULL) {
    return;
  }
  tmpfs_node_t* node = ctx->head;
  while(node != NULL) {
    tmpfs_node_t* next = node->next;
    if(node->data != NULL) {
      kfree(node->data);
    }
    kfree(node);
    node = next;
  }
  kfree(ctx);
}

static int tmpfs_symlink(void* opaque, const char* target, const char* path) {
  tmpfs_ctx_t* ctx = opaque;
  while(*path == '/') { ++path; }
  if(!*path || strchr(path,'/')) { return -ENOENT; }
  if(strlen(path) >= sizeof(((tmpfs_node_t*)0)->name)) { return -ENAMETOOLONG; }
  size_t length = strlen(target);
  kmutex_lock(&ctx->lock);
  int rc = -EEXIST;
  if(!tmpfs_find_node(ctx,path)) {
    rc = -ENOMEM;
    char* copy = kmalloc(length+1);
    if(copy) {
      tmpfs_node_t* node = tmpfs_create_node(ctx,path,S_IFLNK | 0777);
      if(node) {
        memcpy(copy,target,length+1);
        node->data = (uint8_t*)copy;
        node->size = length;
        node->capacity = length+1;
        rc = 0;
      } else { kfree(copy); }
    }
  }
  kmutex_unlock(&ctx->lock);
  return rc;
}
static int tmpfs_readlink(void* opaque,const char* path,char* buf,size_t size) {
  tmpfs_ctx_t* ctx = opaque;
  while(*path == '/') { ++path; }
  kmutex_lock(&ctx->lock);
  tmpfs_node_t* n = tmpfs_find_node(ctx,path);
  int rc = (!*path || n) ? -EINVAL : -ENOENT;
  if(n && S_ISLNK(n->mode)) {
    size_t copy = size < n->size ? size : n->size;
    memcpy(buf,n->data,copy);
    rc = (int)copy;
  }
  kmutex_unlock(&ctx->lock);
  return rc;
}
static const vfs_fs_driver_t tmpfs_driver = {
  .name = "tmpfs", .readlink=tmpfs_readlink, .symlink=tmpfs_symlink,
  .list = tmpfs_list,
  .read = tmpfs_read,
  .read_all = tmpfs_read_all,
  .write = tmpfs_driver_write,
  .write_all = tmpfs_driver_write_all,
  .create_file = NULL,
  .truncate_file = NULL,
  .stat = tmpfs_stat_path,
  .open = tmpfs_open,
  .unlink = tmpfs_unlink,
  .mkdir = NULL,
  .rmdir = NULL,
  .rename = NULL,
  .mknod = tmpfs_mknod,
  .chmod = tmpfs_chmod,
  .utimens = tmpfs_utimens,
  .destroy = tmpfs_destroy,
};

int tmpfs_mount_at(const char* path, unsigned long flags) {
  tmpfs_ctx_t* ctx = kmalloc(sizeof(tmpfs_ctx_t));
  if(ctx == NULL) {
    return -ENOMEM;
  }
  kmutex_init(&ctx->lock);
  ctx->head = NULL;
  int rc = vfs_attach(path, &tmpfs_driver, ctx, "tmpfs", flags);
  if(rc) {
    kfree(ctx);
  }
  return rc;
}

bool tmpfs_mount(void) { return tmpfs_mount_at("/tmp", 0) == 0; }
