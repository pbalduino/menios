#include <errno.h>
#include <kernel/poll.h>
#include <kernel/proc.h>
#include <sys/fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <kernel/condvar.h>
#include <kernel/file.h>
#include <kernel/fs/core.h>
#include <kernel/heap.h>
#include <kernel/mutex.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>

#define PIPE_BUFFER_SIZE 4096u

typedef struct pipe_shared_t {
  file_t *read_file, *write_file;
  kmutex_t   lock;
  kcondvar_t readable;
  kcondvar_t writable;
  uint8_t    buffer[PIPE_BUFFER_SIZE];
  size_t     head;
  size_t     tail;
  size_t     count;
  uint32_t   readers;
  uint32_t   writers;
  struct timespec atime;
  struct timespec mtime;
  struct timespec ctime;
} pipe_shared_t;

typedef struct pipe_endpoint_t {
  pipe_shared_t* shared;
  bool           is_reader;
  unsigned       status_flags;
} pipe_endpoint_t;

static const file_ops_t pipe_file_ops;

static inline struct timespec pipe_now(void) {
  uint64_t usec = unix_time_us();
  struct timespec ts;
  ts.tv_sec = (time_t)(usec / 1000000ull);
  ts.tv_nsec = (long)((usec % 1000000ull) * 1000ull);
  return ts;
}

static void pipe_shared_init(pipe_shared_t* shared) {
  shared->read_file = shared->write_file = NULL;
  kmutex_init(&shared->lock);
  kcondvar_init(&shared->readable);
  kcondvar_init(&shared->writable);
  shared->head = 0;
  shared->tail = 0;
  shared->count = 0;
  shared->readers = 1;
  shared->writers = 1;
  struct timespec now = pipe_now();
  shared->atime = now;
  shared->mtime = now;
  shared->ctime = now;
}

static void pipe_shared_write(pipe_shared_t* shared, const uint8_t* data, size_t length) {
  bool was_empty = shared->count == 0;
  for(size_t idx = 0; idx < length; idx++) {
    shared->buffer[shared->tail] = data[idx];
    shared->tail = (shared->tail + 1) % PIPE_BUFFER_SIZE;
  }
  shared->count += length;
  if(was_empty && length) { poll_file_notify(shared->read_file, POLLIN); }
}

static void pipe_shared_consume(pipe_shared_t* shared, size_t length) {
  bool was_full = shared->count == PIPE_BUFFER_SIZE;
  shared->head = (shared->head + length) % PIPE_BUFFER_SIZE;
  shared->count -= length;
  if(was_full && length) { poll_file_notify(shared->write_file, POLLOUT); }
}

// Copies up to length queued bytes in order without consuming them. A user
// destination may stop short at a fault; the return value counts the bytes
// that reached it.
static size_t pipe_shared_copy(pipe_shared_t* shared, uint8_t* out, size_t length, bool user) {
  size_t copied = 0;
  while(copied < length) {
    size_t at = (shared->head + copied) % PIPE_BUFFER_SIZE;
    size_t piece = PIPE_BUFFER_SIZE - at;
    if(piece > length - copied) { piece = length - copied; }
    if(!user) {
      memcpy(out + copied, shared->buffer + at, piece);
    } else if(!proc_user_copy_out(current, (virt_addr_t)(uintptr_t)(out + copied), shared->buffer + at, piece)) {
      break;
    }
    copied += piece;
  }
  return copied;
}

static int64_t pipe_read_common(file_t* file, void* buffer, size_t length, bool user) {
  if(length == 0) {
    return 0;
  }

  pipe_endpoint_t* endpoint = (pipe_endpoint_t*)file->private_data;
  if(endpoint == NULL || !endpoint->is_reader) {
    return -EBADF;
  }

  pipe_shared_t* shared = endpoint->shared;
  kmutex_lock(&shared->lock);
  while(shared->count == 0) {
    if(proc_signal_has_unblocked(current)) { kmutex_unlock(&shared->lock); return -EINTR; }
    if(shared->writers == 0) {
      kmutex_unlock(&shared->lock);
      return 0;
    }
    if(__atomic_load_n(&endpoint->status_flags, __ATOMIC_ACQUIRE) & O_NONBLOCK) {
      kmutex_unlock(&shared->lock);
      return -EAGAIN;
    }
    kcondvar_wait(&shared->readable, &shared->lock);
  }

  // The destination is checked only now, after any wait, and bytes leave the
  // queue only once they are in it. A destination revoked during the wait
  // returns EFAULT with the data still queued, in order, for the next read.
  size_t chunk = shared->count < length ? shared->count : length;
  size_t copied = pipe_shared_copy(shared, (uint8_t*)buffer, chunk, user);
  if(copied) {
    pipe_shared_consume(shared, copied);
    shared->atime = pipe_now();
    kcondvar_signal(&shared->writable);
  }
  // A write wakes one reader. Pass that wakeup on if a short read or a
  // failed copy left data for another reader already asleep on this pipe.
  if(shared->count) { kcondvar_signal(&shared->readable); }
  kmutex_unlock(&shared->lock);

  return copied ? (int64_t)copied : -EFAULT;
}

static int64_t pipe_read_impl(file_t* file, void* buffer, size_t length) {
  return pipe_read_common(file, buffer, length, false);
}

static int64_t pipe_read_user(file_t* file, void* buffer, size_t length) {
  return pipe_read_common(file, buffer, length, true);
}

static int64_t pipe_write_impl(file_t* file, const void* buffer, size_t length) {
  if(length == 0) {
    return 0;
  }

  pipe_endpoint_t* endpoint = (pipe_endpoint_t*)file->private_data;
  if(endpoint == NULL || endpoint->is_reader) {
    return -EBADF;
  }

  pipe_shared_t* shared = endpoint->shared;
  const uint8_t* data = (const uint8_t*)buffer;
  size_t total = 0;

  kmutex_lock(&shared->lock);
  while(total < length) {
    if(shared->readers == 0) {
      kmutex_unlock(&shared->lock);
      return (total > 0) ? (int64_t)total : -EPIPE;
    }

    // Writes up to the pipe capacity remain atomic in nonblocking mode.
    if((__atomic_load_n(&endpoint->status_flags, __ATOMIC_ACQUIRE) & O_NONBLOCK) &&
       (shared->count == PIPE_BUFFER_SIZE ||
        (length <= PIPE_BUFFER_SIZE && PIPE_BUFFER_SIZE-shared->count < length))) {
      kmutex_unlock(&shared->lock);
      return total ? (int64_t)total : -EAGAIN;
    }

    while(shared->count == PIPE_BUFFER_SIZE) {
      if(proc_signal_has_unblocked(current)) { kmutex_unlock(&shared->lock); return total ? (int64_t)total : -EINTR; }
      if(shared->readers == 0) {
        kmutex_unlock(&shared->lock);
        return total ? (int64_t)total : -EPIPE;
      }
      kcondvar_wait(&shared->writable, &shared->lock);
    }

    size_t space = PIPE_BUFFER_SIZE - shared->count;
    size_t remaining = length - total;
    size_t chunk = space < remaining ? space : remaining;
    pipe_shared_write(shared, data + total, chunk);
    total += chunk;
    if(chunk > 0) {
      struct timespec now = pipe_now();
      shared->mtime = now;
      shared->ctime = now;
    }
    kcondvar_signal(&shared->readable);

    if(chunk == 0) {
      break;
    }
  }
  kmutex_unlock(&shared->lock);

  return (int64_t)total;
}

static int pipe_close_impl(file_t* file) {
  pipe_endpoint_t* endpoint = (pipe_endpoint_t*)file->private_data;
  if(endpoint == NULL) {
    return -EINVAL;
  }

  pipe_shared_t* shared = endpoint->shared;
  bool cleanup = false;

  kmutex_lock(&shared->lock);
  if(endpoint->is_reader) {
    if(shared->readers > 0) {
      shared->readers--;
    }
    if(shared->readers == 0) {
      serial_printf("pipe_close: readers=0 writers=%u\n", shared->writers);
      kcondvar_broadcast(&shared->writable);
    }
  } else {
    if(shared->writers > 0) {
      shared->writers--;
    }
    if(shared->writers == 0) {
      serial_printf("pipe_close: writers=0 readers=%u\n", shared->readers);
      kcondvar_broadcast(&shared->readable);
    }
  }
  if(endpoint->is_reader) {
    shared->read_file = NULL;
    poll_file_notify(shared->write_file, POLLERR);
  } else {
    shared->write_file = NULL;
    poll_file_notify(shared->read_file, POLLIN | POLLHUP);
  }
  shared->ctime = pipe_now();
  cleanup = (shared->readers == 0 && shared->writers == 0);
  kmutex_unlock(&shared->lock);

  kfree(endpoint);
  if(cleanup) {
    kfree(shared);
  }

  return 0;
}

static int pipe_stat_impl(file_t* file, struct stat* out_stat) {
  if(file == NULL || out_stat == NULL) {
    return -EINVAL;
  }
  pipe_endpoint_t* endpoint = (pipe_endpoint_t*)file->private_data;
  if(endpoint == NULL || endpoint->shared == NULL) {
    return -EINVAL;
  }

  pipe_shared_t* shared = endpoint->shared;
  kmutex_lock(&shared->lock);
  size_t count = shared->count;
  struct timespec atime = shared->atime;
  struct timespec mtime = shared->mtime;
  struct timespec ctime = shared->ctime;
  kmutex_unlock(&shared->lock);

  fs_path_info_t info;
  memset(&info, 0, sizeof(info));
  info.block_size = PIPE_BUFFER_SIZE;
  info.size = count;
  info.inode = (uint64_t)(uintptr_t)shared;
  info.is_directory = false;
  info.is_read_only = (file->mode & FILE_MODE_WRITE) == 0;
  info.has_mode = true;

  mode_t perms = 0;
  if(file->mode & FILE_MODE_READ) {
    perms |= 0444;
  }
  if(file->mode & FILE_MODE_WRITE) {
    perms |= 0222;
  }
  info.mode = S_IFIFO | (perms ? perms : 0600);
  info.has_times = true;
  info.atime = atime;
  info.mtime = mtime;
  info.ctime = ctime;

  fs_path_info_to_stat(&info, out_stat);
  out_stat->st_rdev = 0;
  return 0;
}

static short pipe_poll(file_t* file) {
  pipe_endpoint_t* endpoint=file->private_data;
  pipe_shared_t* shared=endpoint->shared;
  kmutex_lock(&shared->lock);
  short events=0;
  if(endpoint->is_reader) {
    if(shared->count) { events |= POLLIN; }
    if(!shared->writers) { events |= POLLHUP; }
  } else {
    if(!shared->readers) { events |= POLLERR; }
    if(shared->count<PIPE_BUFFER_SIZE) { events |= POLLOUT; }
  }
  kmutex_unlock(&shared->lock); return events;
}

static const file_ops_t pipe_file_ops = {
  .poll = pipe_poll,
  .read = pipe_read_impl,
  .read_user = pipe_read_user,
  .write = pipe_write_impl,
  .close = pipe_close_impl,
  .seek = NULL,
  .ioctl = NULL,
  .mmap = NULL,
  .stat = pipe_stat_impl,
  .chmod = NULL,
  .utimens = NULL,
};

int pipe_file_flags(file_t* file, int command, unsigned flags) {
  if(!file || file->ops != &pipe_file_ops) { return -EINVAL; }
  pipe_endpoint_t* endpoint = file->private_data;
  if(command == F_GETFL) {
    return (endpoint->is_reader ? O_RDONLY : O_WRONLY) |
           __atomic_load_n(&endpoint->status_flags, __ATOMIC_ACQUIRE);
  }
  if(command != F_SETFL || (flags & ~(O_ACCMODE | O_NONBLOCK))) { return -EINVAL; }
  __atomic_store_n(&endpoint->status_flags, flags & O_NONBLOCK, __ATOMIC_RELEASE);
  return 0;
}

int pipe_create(file_t** read_end, file_t** write_end) {
  if(read_end == NULL || write_end == NULL) {
    return -EINVAL;
  }

  pipe_shared_t* shared = kmalloc(sizeof(pipe_shared_t));
  if(shared == NULL) {
    return -ENOMEM;
  }
  pipe_shared_init(shared);

  pipe_endpoint_t* reader = kmalloc(sizeof(pipe_endpoint_t));
  if(reader == NULL) {
    kfree(shared);
    return -ENOMEM;
  }

  pipe_endpoint_t* writer = kmalloc(sizeof(pipe_endpoint_t));
  if(writer == NULL) {
    kfree(reader);
    kfree(shared);
    return -ENOMEM;
  }

  reader->shared = shared;
  reader->is_reader = true;
  reader->status_flags = 0;
  writer->shared = shared;
  writer->is_reader = false;
  writer->status_flags = 0;

  file_t* read_file = file_create(&pipe_file_ops, reader, FILE_MODE_READ);
  if(read_file == NULL) {
    kfree(writer);
    kfree(reader);
    kfree(shared);
    return -ENOMEM;
  }

  file_t* write_file = file_create(&pipe_file_ops, writer, FILE_MODE_WRITE);
  if(write_file == NULL) {
    file_unref(read_file);
    kfree(writer);
    kfree(shared);
    return -ENOMEM;
  }

  shared->read_file = read_file;
  shared->write_file = write_file;
  *read_end = read_file;
  *write_end = write_file;
  return 0;
}
