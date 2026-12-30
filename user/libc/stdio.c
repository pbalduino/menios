#include <locale.h>
#define _GNU_SOURCE
#include <limits.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/errno.h>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include "stdio_private.h"
#include <menios/pthread_internal.h>
#include <menios/libc_lock.h>

enum {
  FILE_FLAG_CAN_READ   = 1u << 0,
  FILE_FLAG_CAN_WRITE  = 1u << 1,
  FILE_FLAG_APPEND     = 1u << 2,
  FILE_FLAG_EOF        = 1u << 3,
  FILE_FLAG_ERROR      = 1u << 4,
  FILE_FLAG_OWN_BUFFER = 1u << 5,
};

enum {
  FILE_LAST_OP_NONE  = 0,
  FILE_LAST_OP_READ  = 1,
  FILE_LAST_OP_WRITE = 2,
};

#define FILE_DEFAULT_BUFFER_SIZE 4096

static unsigned char stdin_buffer_storage[FILE_DEFAULT_BUFFER_SIZE];
static unsigned char stdout_buffer_storage[FILE_DEFAULT_BUFFER_SIZE];
static unsigned char stderr_buffer_storage[FILE_DEFAULT_BUFFER_SIZE];

static FILE stdin_stream = {
  .fd = STDIN_FILENO,
  .flags = FILE_FLAG_CAN_READ,
  .buffer = stdin_buffer_storage,
  .buffer_size = sizeof(stdin_buffer_storage),
  .buffer_pos = 0,
  .buffer_end = 0,
  .offset = 0,
  .error_number = 0,
  .last_op = FILE_LAST_OP_NONE,
};

static FILE stdout_stream = {
  .fd = STDOUT_FILENO,
  .flags = FILE_FLAG_CAN_WRITE,
  .buffer = stdout_buffer_storage,
  .buffer_size = sizeof(stdout_buffer_storage),
  .buffer_pos = 0,
  .buffer_end = 0,
  .offset = 0,
  .error_number = 0,
  .last_op = FILE_LAST_OP_NONE,
};

static FILE stderr_stream = {
  .fd = STDERR_FILENO,
  .flags = FILE_FLAG_CAN_WRITE,
  .buffer = stderr_buffer_storage,
  .buffer_size = sizeof(stderr_buffer_storage),
  .buffer_pos = 0,
  .buffer_end = 0,
  .offset = 0,
  .error_number = 0,
  .last_op = FILE_LAST_OP_NONE,
};

FILE* stdin = &stdin_stream;
FILE* stdout = &stdout_stream;
FILE* stderr = &stderr_stream;

static void* stream_lock_owner(void) {
#ifdef MENIOS_HOST_TEST
  static _Thread_local char owner;
  return &owner;
#else
  return __menios_pthread_context();
#endif
}

int ftrylockfile(FILE* stream) {
  void* self = stream_lock_owner();
  void* expected = NULL;
  if(__atomic_compare_exchange_n(&stream->lock_owner, &expected, self, false,
                                 __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
    stream->lock_depth = 1;
    return 0;
  }
  if(expected != self) { return 1; }
  stream->lock_depth++;
  return 0;
}

void flockfile(FILE* stream) {
  while(ftrylockfile(stream)) {
#ifdef MENIOS_HOST_TEST
    __asm__ volatile("pause");
#else
    __menios_syscall0(SYS_YIELD);
#endif
  }
}

void funlockfile(FILE* stream) {
  if(--stream->lock_depth == 0) {
    __atomic_store_n(&stream->lock_owner, NULL, __ATOMIC_RELEASE);
  }
}

static void stream_unlock(void* arg) { funlockfile(arg); }

// GCC runs this guard on normal C returns. pthread_exit unwinds the same
// registered handler if a blocking read or write is cancelled.
void __menios_stream_leave(struct __menios_cleanup* guard) {
  if(!guard->arg) { return; }
#ifdef MENIOS_HOST_TEST
  stream_unlock(guard->arg);
#else
  __menios_cleanup_pop(1);
#endif
  guard->arg = NULL;
}

void __menios_stream_enter(struct __menios_cleanup* guard, FILE* stream) {
  guard->arg = stream;
  if(!stream) { return; }
  flockfile(stream);
#ifndef MENIOS_HOST_TEST
  guard->routine = stream_unlock;
  __menios_cleanup_push(guard);
#endif
}

static void stream_mark_error(FILE* stream, int err) {
  if(stream == NULL) {
    return;
  }
  stream->flags |= FILE_FLAG_ERROR;
  stream->error_number = err;
  errno = err;
}

static void stream_reset_buffer(FILE* stream) {
  if(stream == NULL) {
    return;
  }
  stream->buffer_pos = 0;
  stream->buffer_end = 0;
  stream->pushback_count = 0;
}

static bool stream_can_read(const FILE* stream) {
  return stream != NULL && (stream->flags & FILE_FLAG_CAN_READ) != 0;
}

static bool stream_can_write(const FILE* stream) {
  return stream != NULL && (stream->flags & FILE_FLAG_CAN_WRITE) != 0;
}

#ifdef MENIOS_HOST_TEST
#if defined(__linux__)
#define HOST_O_CREAT     0100
#define HOST_O_EXCL      0200
#define HOST_O_TRUNC     01000
#define HOST_O_APPEND    02000
#define HOST_O_DIRECTORY 0200000
#define HOST_O_CLOEXEC   02000000
#elif defined(__APPLE__)
#define HOST_O_CREAT     0200
#define HOST_O_EXCL      0400
#define HOST_O_TRUNC     01000
#define HOST_O_APPEND    00010
#define HOST_O_DIRECTORY 01000000
#define HOST_O_CLOEXEC   02000000
#else
#define HOST_O_CREAT     0100
#define HOST_O_EXCL      0200
#define HOST_O_TRUNC     01000
#define HOST_O_APPEND    02000
#define HOST_O_DIRECTORY 0200000
#define HOST_O_CLOEXEC   02000000
#endif

static int host_translate_open_flags(int menios_flags) {
  int host = 0;

  switch(menios_flags & O_ACCMODE) {
    case O_RDONLY:
      host |= O_RDONLY;
      break;
    case O_WRONLY:
      host |= O_WRONLY;
      break;
    case O_RDWR:
      host |= O_RDWR;
      break;
    default:
      break;
  }

  if(menios_flags & O_CREAT) {
    host |= HOST_O_CREAT;
  }
  if(menios_flags & O_EXCL) {
    host |= HOST_O_EXCL;
  }
  if(menios_flags & O_TRUNC) {
    host |= HOST_O_TRUNC;
  }
  if(menios_flags & O_APPEND) {
    host |= HOST_O_APPEND;
  }
  if(menios_flags & O_DIRECTORY) {
    host |= HOST_O_DIRECTORY;
  }
  if(menios_flags & O_CLOEXEC) {
    host |= HOST_O_CLOEXEC;
  }

  return host;
}
#endif /* MENIOS_HOST_TEST */

static int stream_flush_write(FILE* stream) {
  if(stream == NULL) {
    errno = EINVAL;
    return -1;
  }

  if(stream->last_op != FILE_LAST_OP_WRITE) {
    return 0;
  }

  size_t pending = stream->buffer_pos;
  size_t offset  = 0;

  while(offset < pending) {
    size_t remaining = pending - offset;
    ssize_t rc = write(stream->fd, stream->buffer + offset, remaining);
    if(rc < 0) {
      stream_mark_error(stream, errno);
      if(offset < pending) {
        memmove(stream->buffer, stream->buffer + offset, pending - offset);
        stream->buffer_pos = pending - offset;
      }
      return -1;
    }

    if(rc == 0) {
      stream_mark_error(stream, EIO);
      return -1;
    }

    offset += (size_t)rc;
    stream->offset += (off_t)rc;
  }

  stream->buffer_pos = 0;
  stream->buffer_end = 0;
  return 0;
}

static int stream_prepare_for_read(FILE* stream) {
  if(stream == NULL) {
    errno = EINVAL;
    return -1;
  }

  if(!stream_can_read(stream)) {
    stream_mark_error(stream, EBADF);
    return -1;
  }

  if(stream->last_op == FILE_LAST_OP_WRITE) {
    if(stream_flush_write(stream) < 0) {
      return -1;
    }
    stream->last_op = FILE_LAST_OP_NONE;
  }

  if(stream->last_op != FILE_LAST_OP_READ) {
    stream_reset_buffer(stream);
  }

  stream->last_op = FILE_LAST_OP_READ;
  stream->flags &= ~FILE_FLAG_EOF;
  return 0;
}

static int stream_prepare_for_write(FILE* stream) {
  if(stream == NULL) {
    errno = EINVAL;
    return -1;
  }

  if(!stream_can_write(stream)) {
    stream_mark_error(stream, EBADF);
    return -1;
  }

  if(stream->last_op == FILE_LAST_OP_READ) {
    size_t unread = 0;
    if(stream->buffer_end > stream->buffer_pos) {
      unread = stream->buffer_end - stream->buffer_pos;
    }
    unread += stream->pushback_count;
    if(unread > 0) {
      off_t rc = lseek(stream->fd, -(off_t)unread, SEEK_CUR);
      if(rc < 0) {
        stream_mark_error(stream, errno);
        return -1;
      }
      stream->offset = rc;
    }
    stream_reset_buffer(stream);
  }

  stream->last_op = FILE_LAST_OP_WRITE;
  stream->flags &= ~FILE_FLAG_EOF;
  return 0;
}

static bool parse_mode_string(const char* mode,
                              int* open_flags,
                              unsigned* file_flags) {
  if(mode == NULL || mode[0] == '\0') {
    return false;
  }

  char primary = mode[0];
  bool plus = false;

  for(const char* cursor = mode + 1; *cursor != '\0'; ++cursor) {
    if(*cursor == '+') {
      if(plus) {
        return false;
      }
      plus = true;
      continue;
    }

    if(*cursor == 'b' || *cursor == 't') {
      continue;
    }

    return false;
  }

  unsigned flags = 0;
  int oflags = 0;

  switch(primary) {
    case 'r':
      oflags = plus ? O_RDWR : O_RDONLY;
      flags = FILE_FLAG_CAN_READ | (plus ? FILE_FLAG_CAN_WRITE : 0u);
      break;
    case 'w':
      oflags = plus ? (O_RDWR | O_CREAT | O_TRUNC)
                    : (O_WRONLY | O_CREAT | O_TRUNC);
      flags = FILE_FLAG_CAN_WRITE | (plus ? FILE_FLAG_CAN_READ : 0u);
      break;
    case 'a':
      oflags = plus ? (O_RDWR | O_CREAT | O_APPEND)
                    : (O_WRONLY | O_CREAT | O_APPEND);
      flags = FILE_FLAG_CAN_WRITE | FILE_FLAG_APPEND
              | (plus ? FILE_FLAG_CAN_READ : 0u);
      break;
    default:
      return false;
  }

  *open_flags = oflags;
  *file_flags = flags;
  return true;
}

static bool multiply_will_overflow(size_t a, size_t b, size_t* out) {
  if(a == 0 || b == 0) {
    *out = 0;
    return true;
  }
  if(b > SIZE_MAX / a) {
    return false;
  }
  *out = a * b;
  return true;
}

// Dynamic streams stay registered until fclose or the final process flush.
static atomic_flag open_streams_lock = ATOMIC_FLAG_INIT;
static FILE* open_streams;

static FILE* register_stream(FILE* stream) {
  libc_lock(&open_streams_lock);
  stream->next_open = open_streams;
  open_streams = stream;
  libc_unlock(&open_streams_lock);
  return stream;
}

FILE* fopen(const char* filename, const char* mode) {
  if(filename == NULL || mode == NULL) {
    errno = EINVAL;
    return NULL;
  }

  int open_flags = 0;
  unsigned file_flags = 0;
  if(!parse_mode_string(mode, &open_flags, &file_flags)) {
    errno = EINVAL;
    return NULL;
  }

#ifdef MENIOS_HOST_TEST
  int fd = open(filename, host_translate_open_flags(open_flags), 0644);
#else
  int fd = open(filename, open_flags, 0644);
#endif
  if(fd < 0) {
    return NULL;
  }

  FILE* stream = (FILE*)malloc(sizeof(FILE));
  if(stream == NULL) {
    int saved = errno;
    close(fd);
    errno = saved != 0 ? saved : ENOMEM;
    return NULL;
  }

  unsigned char* buffer = (unsigned char*)malloc(FILE_DEFAULT_BUFFER_SIZE);
  if(buffer == NULL) {
    int saved = errno;
    close(fd);
    free(stream);
    errno = saved != 0 ? saved : ENOMEM;
    return NULL;
  }

  stream->lock_owner = NULL;
  stream->lock_depth = 0;
  stream->orientation = 0;
  stream->pushback_count = 0;
  stream->buffering = _IOFBF;
  stream->child = 0;
  stream->fd = fd;
  stream->flags = file_flags | FILE_FLAG_OWN_BUFFER;
  stream->buffer = buffer;
  stream->buffer_size = FILE_DEFAULT_BUFFER_SIZE;
  stream->buffer_pos = 0;
  stream->buffer_end = 0;
  stream->offset = 0;
  stream->error_number = 0;
  stream->last_op = FILE_LAST_OP_NONE;
  stream->flags &= ~(FILE_FLAG_EOF | FILE_FLAG_ERROR);

  int seek_origin = (file_flags & FILE_FLAG_APPEND) ? SEEK_END : SEEK_CUR;
  off_t position = lseek(fd, 0, seek_origin);
  if(position >= 0) {
    stream->offset = position;
  }

  return register_stream(stream);
}

FILE* fdopen(int fd, const char* mode) {
  if(mode == NULL || fd < 0) {
    errno = EINVAL;
    return NULL;
  }

  int open_flags = 0;
  unsigned file_flags = 0;
  if(!parse_mode_string(mode, &open_flags, &file_flags)) {
    errno = EINVAL;
    return NULL;
  }

  FILE* stream = (FILE*)malloc(sizeof(FILE));
  if(stream == NULL) {
    errno = ENOMEM;
    return NULL;
  }

  unsigned char* buffer = (unsigned char*)malloc(FILE_DEFAULT_BUFFER_SIZE);
  if(buffer == NULL) {
    free(stream);
    errno = ENOMEM;
    return NULL;
  }

  stream->lock_owner = NULL;
  stream->lock_depth = 0;
  stream->orientation = 0;
  stream->pushback_count = 0;
  stream->buffering = _IOFBF;
  stream->child = 0;
  stream->fd = fd;
  stream->flags = file_flags | FILE_FLAG_OWN_BUFFER;
  stream->buffer = buffer;
  stream->buffer_size = FILE_DEFAULT_BUFFER_SIZE;
  stream->buffer_pos = 0;
  stream->buffer_end = 0;
  stream->offset = 0;
  stream->error_number = 0;
  stream->last_op = FILE_LAST_OP_NONE;
  stream->flags &= ~(FILE_FLAG_EOF | FILE_FLAG_ERROR);

  off_t position = lseek(fd, 0, SEEK_CUR);
  if(position >= 0) {
    stream->offset = position;
  }

  return register_stream(stream);
}

static int close_underlying_fd(FILE* stream) {
  if(close(stream->fd) < 0) {
    stream_mark_error(stream, errno);
    return -1;
  }
  stream->fd = -1;
  return 0;
}

int fclose(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    errno = EINVAL;
    return EOF;
  }

  int error = 0;
  if(stream->last_op == FILE_LAST_OP_WRITE && stream_flush_write(stream) < 0) {
    error = errno;
  }
  if(close_underlying_fd(stream) < 0 && !error) {
    error = errno;
  }
  if(stream->flags & FILE_FLAG_OWN_BUFFER) {
    free(stream->buffer);
  }

  if(stream == &stdin_stream || stream == &stdout_stream || stream == &stderr_stream) {
    stream->fd = -1;
    stream->buffer = NULL;
    stream->buffer_size = 0;
    stream_reset_buffer(stream);
    stream->last_op = FILE_LAST_OP_NONE;
    stream->flags = 0;
  } else {
    libc_lock(&open_streams_lock);
    FILE** link = &open_streams;
    while(*link && *link != stream) { link = &(*link)->next_open; }
    if(*link) { *link = stream->next_open; }
    libc_unlock(&open_streams_lock);
    __menios_stream_leave(&guard);
    free(stream);
  }

  if(error) {
    errno = error;
    return EOF;
  }
  return 0;
}

// The exit owner calls this once, after all user callbacks. Pin each stream
// with its FILE lock before dropping the list lock. fclose takes these locks
// in the opposite order, so never wait for a FILE while holding the list lock.
void __menios_flush_open_streams(void) {
  fflush(stdin);  // freopen may have made stdin an output stream.
  fflush(NULL);
  for(;;) {
    libc_lock(&open_streams_lock);
    FILE* stream = open_streams;
    if(!stream) { libc_unlock(&open_streams_lock); return; }
    if(ftrylockfile(stream)) {
      libc_unlock(&open_streams_lock);
#ifndef MENIOS_HOST_TEST
      __menios_syscall0(SYS_YIELD);
#endif
      continue;
    }
    open_streams = stream->next_open;
    libc_unlock(&open_streams_lock);
    stream_flush_write(stream);
    funlockfile(stream);
  }
}

int fflush(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    int rc_stdout = fflush(stdout);
    int rc_stderr = fflush(stderr);
    return (rc_stdout == 0 && rc_stderr == 0) ? 0 : EOF;
  }

  if(stream->last_op == FILE_LAST_OP_WRITE) {
    if(stream_flush_write(stream) < 0) {
      return EOF;
    }
    stream->last_op = FILE_LAST_OP_NONE;
  } else if(stream->last_op == FILE_LAST_OP_READ) {
    stream_reset_buffer(stream);
    stream->last_op = FILE_LAST_OP_NONE;
  }

  return 0;
}

long ftell(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    errno = EINVAL;
    return -1;
  }

  off_t position = stream->offset;

  if(stream->last_op == FILE_LAST_OP_READ) {
    position -= stream->pushback_count;
    if(stream->buffer_end >= stream->buffer_pos) {
      position -= (off_t)(stream->buffer_end - stream->buffer_pos);
    }
  } else if(stream->last_op == FILE_LAST_OP_WRITE) {
    position += (off_t)stream->buffer_pos;
  }

  return (long)position;
}

int fseek(FILE* stream, long offset, int whence) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    errno = EINVAL;
    return -1;
  }

  if(stream->last_op == FILE_LAST_OP_WRITE) {
    if(stream_flush_write(stream) < 0) {
      return -1;
    }
  }

  if(stream->last_op == FILE_LAST_OP_READ && whence == SEEK_CUR) {
    offset -= stream->pushback_count;
    if(stream->buffer_end >= stream->buffer_pos) {
      offset -= (long)(stream->buffer_end - stream->buffer_pos);
    }
  }

  off_t rc = lseek(stream->fd, (off_t)offset, whence);
  if(rc < 0) {
    stream_mark_error(stream, errno);
    return -1;
  }

  stream->offset = rc;
  stream_reset_buffer(stream);
  stream->last_op = FILE_LAST_OP_NONE;
  stream->flags &= ~(FILE_FLAG_EOF);
  return 0;
}

void rewind(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    return;
  }
  fseek(stream, 0, SEEK_SET);
  clearerr(stream);
}

static size_t stream_read(void* ptr, size_t size, size_t nmemb, FILE* stream) {
  if(ptr == NULL || stream == NULL) {
    errno = EINVAL;
    return 0;
  }

  if(size == 0 || nmemb == 0) {
    return 0;
  }

  size_t total = 0;
  if(!multiply_will_overflow(size, nmemb, &total)) {
    errno = EOVERFLOW;
    stream_mark_error(stream, EOVERFLOW);
    return 0;
  }

  if(stream_prepare_for_read(stream) < 0) {
    return 0;
  }

  unsigned char* out = (unsigned char*)ptr;
  size_t bytes_read = 0;

  while(stream->pushback_count && bytes_read < total) {
    out[bytes_read++] = stream->pushback[--stream->pushback_count];
  }
  while(bytes_read < total) {
    if(stream->buffer_pos < stream->buffer_end) {
      size_t available = stream->buffer_end - stream->buffer_pos;
      size_t need = total - bytes_read;
      size_t to_copy = (available < need) ? available : need;
      memcpy(out + bytes_read, stream->buffer + stream->buffer_pos, to_copy);
      stream->buffer_pos += to_copy;
      bytes_read += to_copy;
      continue;
    }

    ssize_t rc = read(stream->fd, stream->buffer, stream->buffer_size);
    if(rc < 0) {
      stream_mark_error(stream, errno);
      break;
    }
    if(rc == 0) {
      stream->flags |= FILE_FLAG_EOF;
      break;
    }

    stream->buffer_pos = 0;
    stream->buffer_end = (size_t)rc;
    stream->offset += (off_t)rc;
  }

  return bytes_read / size;
}

static size_t stream_write(const void* ptr, size_t size, size_t nmemb, FILE* stream) {
  if(ptr == NULL || stream == NULL) {
    errno = EINVAL;
    return 0;
  }

  if(size == 0 || nmemb == 0) {
    return 0;
  }

  size_t total = 0;
  if(!multiply_will_overflow(size, nmemb, &total)) {
    errno = EOVERFLOW;
    stream_mark_error(stream, EOVERFLOW);
    return 0;
  }

  if(stream_prepare_for_write(stream) < 0) {
    return 0;
  }

  const unsigned char* in = (const unsigned char*)ptr;
  size_t bytes_written = 0;

  while(bytes_written < total) {
    size_t space = stream->buffer_size - stream->buffer_pos;
    if(space == 0) {
      if(stream_flush_write(stream) < 0) {
        return bytes_written / size;
      }
      stream->last_op = FILE_LAST_OP_WRITE;
      space = stream->buffer_size;
    }

    size_t remaining = total - bytes_written;

    if(remaining >= stream->buffer_size && stream->buffer_pos == 0) {
      size_t chunk = remaining;
      ssize_t rc = write(stream->fd, in + bytes_written, chunk);
      if(rc < 0) {
        stream_mark_error(stream, errno);
        break;
      }
      if(rc == 0) {
        stream_mark_error(stream, EIO);
        break;
      }
      bytes_written += (size_t)rc;
      stream->offset += (off_t)rc;
      continue;
    }

    size_t to_copy = (remaining < space) ? remaining : space;
    memcpy(stream->buffer + stream->buffer_pos, in + bytes_written, to_copy);
    stream->buffer_pos += to_copy;
    bytes_written += to_copy;
  }

  if(stream->buffering==_IOLBF && memchr(in,'\n',bytes_written) && stream_flush_write(stream)<0) { return 0; }
  return bytes_written / size;
}

static int stream_orient(FILE* stream, int mode) {
  if(!stream) { errno = EINVAL; return 0; }
  if(!stream->orientation && mode) { stream->orientation = mode > 0 ? 1 : -1; }
  return stream->orientation;
}

int fwide(FILE* stream, int mode) {
  STREAM_GUARD(stream);
  return stream_orient(stream, mode);
}

size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream) {
  STREAM_GUARD(stream);
  if(stream && stream_orient(stream, -1) > 0) { return 0; }
  return stream_read(ptr, size, nmemb, stream);
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream) {
  STREAM_GUARD(stream);
  if(stream && stream_orient(stream, -1) > 0) { return 0; }
  return stream_write(ptr, size, nmemb, stream);
}

// Called while the outer wide I/O operation holds the stream lock.
size_t __menios_wide_read(void* stream, unsigned char* dst, size_t n) {
  return stream_read(dst, 1, n, stream);
}
size_t __menios_wide_write(void* stream, const unsigned char* src, size_t n) {
  return stream_write(src, 1, n, stream);
}
int __menios_wide_unread(void* cookie, const unsigned char* bytes, size_t n) {
  FILE* stream = cookie;
  if(stream_prepare_for_read(stream) < 0 || n > sizeof(stream->pushback) - stream->pushback_count) {
    return -1;
  }
  while(n) { stream->pushback[stream->pushback_count++] = bytes[--n]; }
  return 0;
}
int __menios_wide_error(void* stream) { return ferror(stream); }
void __menios_wide_encoding_error(void* stream) { stream_mark_error(stream, EILSEQ); }

int setvbuf(FILE* stream,char* buffer,int mode,size_t size) {
  STREAM_GUARD(stream);
  if(!stream || stream->last_op != FILE_LAST_OP_NONE || mode < _IOFBF || mode > _IONBF) {
    errno=EINVAL; return -1;
  }
  if(mode == _IONBF) { size=1; buffer=NULL; }
  if(!size) { size=BUFSIZ; }
  bool own=!buffer;
  if(own && !(buffer=malloc(size))) { errno=ENOMEM; return -1; }
  if(stream->flags & FILE_FLAG_OWN_BUFFER) { free(stream->buffer); }
  stream->flags &= ~FILE_FLAG_OWN_BUFFER;
  if(own) { stream->flags |= FILE_FLAG_OWN_BUFFER; }
  stream->buffer=(unsigned char*)buffer;
  stream->buffer_size=size;
  stream->buffering=mode;
  stream_reset_buffer(stream);
  return 0;
}

void setbuffer(FILE* f,char* buf,size_t size) { (void)setvbuf(f,buf,buf ? _IOFBF : _IONBF,size); }
void setbuf(FILE* f,char* buf) { setbuffer(f,buf,BUFSIZ); }

int vdprintf(int fd,const char* format,va_list args) {
  va_list measure;
  va_copy(measure,args);
  int length=vsnprintf(NULL,0,format,measure);
  va_end(measure);
  if(length<0) { return -1; }
  char* data=malloc((size_t)length+1);
  if(!data) { errno=ENOMEM; return -1; }
  vsnprintf(data,(size_t)length+1,format,args);
  int done=0;
  while(done<length) {
    ssize_t n=write(fd,data+done,(size_t)(length-done));
    if(n<0 && errno==EINTR) { continue; }
    if(n<=0) { if(!n) { errno=EIO; } length=-1; break; }
    done+=(int)n;
  }
  free(data);
  return length;
}

int dprintf(int fd,const char* fmt,...) {
  va_list args;
  va_start(args,fmt);
  int rc=vdprintf(fd,fmt,args);
  va_end(args);
  return rc;
}

FILE* popen(const char* command,const char* mode) {
  if(!command || !mode || (strcmp(mode,"r") && strcmp(mode,"w"))) { errno=EINVAL; return NULL; }
  int fds[2];
  if(pipe(fds)) { return NULL; }
  bool reading=mode[0]=='r';
  int parent=fds[!reading], child=fds[reading];
  if(fcntl(parent,F_SETFD,FD_CLOEXEC)<0) { close(parent); close(child); return NULL; }
  FILE* stream=fdopen(parent,mode);
  if(!stream) { close(parent); close(child); return NULL; }
  pid_t pid=fork();
  if(pid==0) {
    close(parent);
    int target=reading ? STDOUT_FILENO : STDIN_FILENO;
    if(dup2(child,target)<0) { _exit(127); }
    if(child!=target) { close(child); }
    char* args[]={"mosh","-c",(char*)command,NULL};
    execv("/bin/mosh",args);
    _exit(127);
  }
  close(child);
  if(pid<0) { int err=errno; fclose(stream); errno=err; return NULL; }
  stream->child=pid;
  return stream;
}

int pclose(FILE* stream) {
  if(!stream || !stream->child) { errno=EINVAL; return -1; }
  pid_t pid=stream->child;
  int error=fclose(stream) ? errno : 0;
  int status;
  pid_t rc;
  do { rc=waitpid(pid,&status,0); } while(rc<0 && errno==EINTR);
  if(error) { errno=error; return -1; }
  return rc==pid ? status : -1;
}

int feof(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    return 0;
  }
  return (stream->flags & FILE_FLAG_EOF) ? 1 : 0;
}

int fileno(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    errno = EBADF;
    return -1;
  }
  return stream->fd;
}

int ferror(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    return 0;
  }
  return (stream->flags & FILE_FLAG_ERROR) ? 1 : 0;
}

void clearerr(FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL) {
    return;
  }
  stream->flags &= ~(FILE_FLAG_ERROR | FILE_FLAG_EOF);
  stream->error_number = 0;
}

FILE* freopen(const char* filename, const char* mode, FILE* stream) {
  STREAM_GUARD(stream);
  if(filename == NULL || mode == NULL || stream == NULL) {
    errno = EINVAL;
    return NULL;
  }

  if(stream_flush_write(stream) < 0) {
    return NULL;
  }

  stream_reset_buffer(stream);

  int open_flags = 0;
  unsigned file_flags = 0;
  if(!parse_mode_string(mode, &open_flags, &file_flags)) {
    errno = EINVAL;
    return NULL;
  }

  if(close_underlying_fd(stream) < 0) {
    return NULL;
  }

  int fd = open(filename, open_flags, 0644);
  if(fd < 0) {
    return NULL;
  }

  stream->fd = fd;
  stream->orientation = 0;
  unsigned preserved = stream->flags & FILE_FLAG_OWN_BUFFER;
  stream->flags = file_flags | preserved;
  stream_reset_buffer(stream);
  stream->offset = 0;
  stream->error_number = 0;
  stream->flags &= ~(FILE_FLAG_ERROR | FILE_FLAG_EOF);
  stream->last_op = FILE_LAST_OP_NONE;

  int origin = (file_flags & FILE_FLAG_APPEND) ? SEEK_END : SEEK_CUR;
  off_t pos = lseek(fd, 0, origin);
  if(pos >= 0) {
    stream->offset = pos;
  }

  return stream;
}

int remove(const char* path) {
  if(path == NULL) {
    errno = EINVAL;
    return -1;
  }

  if(unlink(path) == 0) {
    return 0;
  }

  if(errno == EISDIR) {
    if(rmdir(path) == 0) {
      return 0;
    }
  }

  return -1;
}

int rename(const char* oldpath, const char* newpath) {
  if(oldpath == NULL || newpath == NULL) {
    errno = EINVAL;
    return -1;
  }

  long rc = __menios_syscall2(SYS_RENAME, (long)oldpath, (long)newpath);
  if(rc < 0) {
    errno = (int)(-rc);
    return -1;
  }

  errno = 0;
  return 0;
}

typedef struct {
  char*  start;
  size_t capacity;
  size_t index;
  size_t written;
} fmt_buffer_t;

static void buffer_putc(fmt_buffer_t* buffer, char ch) {
  if(buffer->start != NULL && buffer->capacity > 0 && buffer->index < buffer->capacity - 1) {
    buffer->start[buffer->index] = ch;
  }
  buffer->index++;
  buffer->written++;
}

static void buffer_puts(fmt_buffer_t* buffer, const char* text, size_t length) {
  for(size_t i = 0; i < length; i++) {
    buffer_putc(buffer, text[i]);
  }
}

// Precision is a byte limit for narrow printf. Never emit part of a scalar.
static int format_wide_text(fmt_buffer_t* buffer, const wchar_t* text, bool single,
                            size_t limit, int width, bool left) {
  size_t chars = 0, bytes = 0;
  char encoded[MB_LEN_MAX];
  while(bytes < limit && (single ? chars == 0 : text[chars] != 0)) {
    size_t n = utf8_encode(text[chars], encoded);
    if(!n) { errno = EILSEQ; return -1; }
    if(n > limit - bytes) { break; }
    bytes += n;
    ++chars;
  }
  size_t padding = (size_t)width > bytes ? (size_t)width - bytes : 0;
  if(!left) { for(size_t i = 0; i < padding; ++i) { buffer_putc(buffer, ' '); } }
  for(size_t i = 0; i < chars; ++i) {
    size_t n = utf8_encode(text[i], encoded);
    buffer_puts(buffer, encoded, n);
  }
  if(left) { for(size_t i = 0; i < padding; ++i) { buffer_putc(buffer, ' '); } }
  return 0;
}

static void format_number(fmt_buffer_t* buffer,
                          unsigned long magnitude,
                          bool is_negative,
                          unsigned base,
                          bool uppercase,
                          bool left_align,
                          bool zero_pad,
                          int field_width,
                          int precision,
                          bool precision_specified,
                          bool force_sign,
                          bool space_sign,
                          const char* prefix, char grouping) {
  char digits_buf[64];
  size_t digit_index = 0;
  const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";

  if(magnitude == 0) {
    digits_buf[digit_index++] = '0';
  } else {
    while(magnitude != 0 && digit_index < sizeof(digits_buf)) {
      digits_buf[digit_index++] = digits[magnitude % base];
      magnitude /= base;
    }
  }

  if(precision_specified && precision == 0 && digit_index == 1 && digits_buf[0] == '0') {
    digit_index = 0;
  }

  if(left_align) {
    zero_pad = false;
  }

  char sign = '\0';
  if(is_negative) {
    sign = '-';
  } else if(force_sign) {
    sign = '+';
  } else if(space_sign) {
    sign = ' ';
  }

  size_t prefix_len = prefix ? strlen(prefix) : 0;
  size_t sign_len = (sign != '\0') ? 1 : 0;

  size_t separators = grouping && digit_index ? (digit_index-1)/3 : 0;
  size_t zero_count = 0;
  if(precision_specified) {
    if(precision > (int)digit_index) {
      zero_count = (size_t)(precision - (int)digit_index);
    }
    zero_pad = false;
  } else if(zero_pad && !left_align && field_width > 0) {
    int needed = field_width - (int)(sign_len + prefix_len + digit_index + separators);
    if(needed > 0) {
      zero_count = (size_t)needed;
    }
  }

  size_t content_len = sign_len + prefix_len + zero_count + digit_index + separators;
  size_t pad_len = 0;
  if(field_width > 0 && (size_t)field_width > content_len) {
    pad_len = (size_t)field_width - content_len;
  }

  if(!left_align) {
    for(size_t i = 0; i < pad_len; i++) {
      buffer_putc(buffer, ' ');
    }
  }

  if(sign != '\0') {
    buffer_putc(buffer, sign);
  }

  if(prefix_len > 0) {
    buffer_puts(buffer, prefix, prefix_len);
  }

  for(size_t i = 0; i < zero_count; i++) {
    buffer_putc(buffer, '0');
  }

  for(size_t i = 0; i < digit_index; i++) {
    if(i && grouping && (digit_index-i)%3 == 0) buffer_putc(buffer,grouping);
    buffer_putc(buffer, digits_buf[digit_index - 1 - i]);
  }

  if(left_align) {
    for(size_t i = 0; i < pad_len; i++) {
      buffer_putc(buffer, ' ');
    }
  }
}

#ifdef MENIOS_HOST_TEST
/* Standalone host stdio tests use the host floating-point formatter. */
extern int __snprintf_chk(char *, size_t, int, size_t, const char *, ...);
#define __menios_fp_snprintf(s,n,...) __snprintf_chk(s,n,0,(size_t)-1,__VA_ARGS__)
#else
extern int __menios_fp_snprintf(char *, size_t, const char *, ...);
#endif

static int menios_vsnprintf(char* dest, size_t size, const char* format, va_list args) {
  fmt_buffer_t buffer = {
    .start = dest,
    .capacity = size,
    .index = 0,
    .written = 0,
  };

  const char* cursor = format;
  while(*cursor != '\0') {
    if(*cursor != '%') {
      buffer_putc(&buffer, *cursor++);
      continue;
    }

    cursor++;

    bool left_align = false;
    bool zero_pad_flag = false;
    bool force_sign = false;
    bool space_sign = false;
    bool alternate_form = false;
    bool grouped = false;

    bool parsing_flags = true;
    while(parsing_flags) {
      switch(*cursor) {
        case '-': left_align = true; cursor++; break;
        case '0': zero_pad_flag = true; cursor++; break;
        case '+': force_sign = true; cursor++; break;
        case ' ': space_sign = true; cursor++; break;
        case '\'': grouped = true; cursor++; break;
        case '#': alternate_form = true; cursor++; break;
        default: parsing_flags = false; break;
      }
    }

    int field_width = 0;
    if(*cursor == '*') {
      cursor++;
      field_width = va_arg(args, int);
      if(field_width < 0) {
        left_align = true;
        field_width = -field_width;
      }
    } else {
      while(*cursor >= '0' && *cursor <= '9') {
        field_width = field_width * 10 + (*cursor - '0');
        cursor++;
      }
    }

    bool precision_specified = false;
    int precision = 0;
    if(*cursor == '.') {
      cursor++;
      precision_specified = true;
      if(*cursor == '*') {
        cursor++;
        precision = va_arg(args, int);
        if(precision < 0) {
          precision_specified = false;
          precision = 0;
        }
      } else {
        while(*cursor >= '0' && *cursor <= '9') {
          precision = precision * 10 + (*cursor - '0');
          cursor++;
        }
      }
    }

    bool long_flag = false;
    if(*cursor == 'l') {
      long_flag = true;
      cursor++;
      if(*cursor == 'l') {
        cursor++;
      }
    }

    bool long_double = *cursor == 'L';
    if(long_double) ++cursor;

    if(left_align) {
      zero_pad_flag = false;
    }

    char spec = *cursor++;
    if(long_flag && (spec == 's' || spec == 'c')) {
      wchar_t wc;
      const wchar_t* text;
      bool single = spec == 'c';
      if(single) { wc = va_arg(args, wint_t); text = &wc; }
      else { text = va_arg(args, const wchar_t*); }
      size_t limit = !single && precision_specified ? (size_t)precision : SIZE_MAX;
      if(format_wide_text(&buffer, text ? text : L"(null)", single, limit, field_width, left_align) < 0) {
        return -1;
      }
      continue;
    }
    switch(spec) {
      case 'd':
      case 'i': {
        long value = long_flag ? va_arg(args, long) : va_arg(args, int);
        bool negative = value < 0;
        unsigned long magnitude = negative ? (unsigned long)(-(value + 1)) + 1 : (unsigned long)value;
        format_number(&buffer,
                      magnitude,
                      negative,
                      10,
                      false,
                      left_align,
                      zero_pad_flag,
                      field_width,
                      precision,
                      precision_specified,
                      force_sign,
                      space_sign,
                      NULL, grouped ? localeconv()->thousands_sep[0] : 0);
        break;
      }
      case 'u':
      case 'o': {
        unsigned long value = long_flag ? va_arg(args, unsigned long) : va_arg(args, unsigned int);
        unsigned base = (spec == 'o') ? 8 : 10;
        const char* prefix = NULL;
        if(spec == 'o' && alternate_form && value != 0) {
          prefix = "0";
        }
        format_number(&buffer,
                      value,
                      false,
                      base,
                      false,
                      left_align,
                      zero_pad_flag,
                      field_width,
                      precision,
                      precision_specified,
                      false,
                      false,
                      prefix, grouped && base == 10 ? localeconv()->thousands_sep[0] : 0);
        break;
      }
      case 'x':
      case 'X': {
        unsigned long value = long_flag ? va_arg(args, unsigned long) : va_arg(args, unsigned int);
        const char* prefix = NULL;
        if(alternate_form && value != 0) {
          prefix = (spec == 'X') ? "0X" : "0x";
        }
        format_number(&buffer,
                      value,
                      false,
                      16,
                      spec == 'X',
                      left_align,
                      zero_pad_flag,
                      field_width,
                      precision,
                      precision_specified,
                      false,
                      false,
                      prefix, 0);
        break;
      }
      case 'p': {
        void* ptr = va_arg(args, void*);
        const char* prefix = "0x";
        format_number(&buffer,
                      (uintptr_t)ptr,
                      false,
                      16,
                      false,
                      left_align,
                      zero_pad_flag,
                      field_width,
                      precision,
                      precision_specified,
                      false,
                      false,
                      prefix, 0);
        break;
      }
      case 'a': case 'A': case 'e': case 'E':
      case 'f': case 'F': case 'g': case 'G': {
        char fmt[18], *p = fmt;
        *p++='%';
        if(left_align) *p++='-';
        if(zero_pad_flag) *p++='0';
        if(force_sign) *p++='+';
        if(space_sign) *p++=' ';
        if(alternate_form) *p++='#';
        if(grouped) *p++='\'';
        memcpy(p,"*.*L",4);
        p+=4;
        *p++=spec;
        *p=0;
        long double value = long_double ? va_arg(args,long double) : va_arg(args,double);
        size_t avail = dest && buffer.index < size ? size-buffer.index : 0;
        int length = __menios_fp_snprintf(avail ? dest+buffer.index : NULL,avail,fmt,
                                         field_width,precision_specified ? precision : -1,value);
        if(length < 0) return -1;
        buffer.index += (size_t)length;
        buffer.written += (size_t)length;
        break;
      }
      case 's': {
        const char* str = va_arg(args, const char*);
        if(str == NULL) {
          str = "(null)";
        }
        size_t len = strlen(str);
        if(precision_specified && precision < (int)len) {
          len = (size_t)precision;
        }
        size_t pad_len = 0;
        if(field_width > 0 && (size_t)field_width > len) {
          pad_len = (size_t)field_width - len;
        }
        if(!left_align) {
          for(size_t i = 0; i < pad_len; i++) {
            buffer_putc(&buffer, ' ');
          }
        }
        buffer_puts(&buffer, str, len);
        if(left_align) {
          for(size_t i = 0; i < pad_len; i++) {
            buffer_putc(&buffer, ' ');
          }
        }
        break;
      }
      case 'c': {
        int ch = va_arg(args, int);
        size_t pad_len = 0;
        if(field_width > 1) {
          pad_len = (size_t)field_width - 1;
        }
        if(!left_align) {
          for(size_t i = 0; i < pad_len; i++) {
            buffer_putc(&buffer, ' ');
          }
        }
        buffer_putc(&buffer, (char)ch);
        if(left_align) {
          for(size_t i = 0; i < pad_len; i++) {
            buffer_putc(&buffer, ' ');
          }
        }
        break;
      }
      case '%':
        buffer_putc(&buffer, '%');
        break;
      default:
        buffer_putc(&buffer, '%');
        buffer_putc(&buffer, spec);
        break;
    }
  }

  if(buffer.start != NULL && buffer.capacity > 0) {
    size_t terminator_index = (buffer.index < buffer.capacity) ? buffer.index : buffer.capacity - 1;
    buffer.start[terminator_index] = '\0';
  }

  return (int)buffer.written;
}

int svprintf(char* str, const char* format, va_list arg) {
  va_list measure;
  va_copy(measure, arg);
  int needed = menios_vsnprintf(NULL, 0, format, measure);
  va_end(measure);

  if(needed < 0) {
    return needed;
  }

  size_t total = (size_t)needed + 1;
  va_list render;
  va_copy(render, arg);
  menios_vsnprintf(str, total, format, render);
  va_end(render);
  return needed;
}

int sprintf(char* str, const char* format, ...) {
  va_list args;
  va_start(args, format);
  int written = svprintf(str, format, args);
  va_end(args);
  return written;
}

int vsprintf(char* str, const char* format, va_list args) {
  if(str == NULL) {
    errno = EINVAL;
    return -1;
  }
  return menios_vsnprintf(str, (size_t)-1, format, args);
}

int vsnprintf(char* str, size_t size, const char* format, va_list args) {
  va_list copy;
  va_copy(copy, args);
  int written = menios_vsnprintf(str, size, format, copy);
  va_end(copy);
  return written;
}

int snprintf(char* str, size_t size, const char* format, ...) {
  va_list args;
  va_start(args, format);
  int written = vsnprintf(str, size, format, args);
  va_end(args);
  return written;
}

static int menios_write_formatted(FILE* stream, const char* format, va_list args) {
  if(stream == NULL) {
    errno = EINVAL;
    return -1;
  }

  va_list measure;
  va_copy(measure, args);
  int required = menios_vsnprintf(NULL, 0, format, measure);
  va_end(measure);

  if(required < 0) {
    return -1;
  }

  size_t length = (size_t)required;
  char* buffer = (char*)malloc(length + 1);
  if(buffer == NULL) {
    errno = ENOMEM;
    return -1;
  }

  va_list render;
  va_copy(render, args);
  menios_vsnprintf(buffer, length + 1, format, render);
  va_end(render);

  size_t written = fwrite(buffer, 1, length, stream);
  int result = (written == length) ? required : -1;
  free(buffer);
  return result;
}

int vfprintf(FILE* stream, const char* format, va_list args) {
  return menios_write_formatted(stream, format, args);
}

int fprintf(FILE* stream, const char* format, ...) {
  va_list args;
  va_start(args, format);
  int rc = vfprintf(stream, format, args);
  va_end(args);
  return rc;
}

int vprintf(const char* format, va_list args) {
  return vfprintf(stdout, format, args);
}

int printf(const char* format, ...) {
  va_list args;
  va_start(args, format);
  int rc = vfprintf(stdout, format, args);
  va_end(args);
  return rc;
}

int fvprintf(FILE* stream, const char* format, va_list arg) {
  return vfprintf(stream, format, arg);
}

int fputs(const char* text, FILE* stream) {
  size_t len = strlen(text);
  size_t written = fwrite(text, 1, len, stream);
  return (written == len) ? 0 : EOF;
}

int fgetc(FILE* stream) {
  if(stream == NULL) {
    errno = EINVAL;
    return EOF;
  }

  unsigned char byte = 0;
  size_t read = fread(&byte, 1, 1, stream);
  if(read != 1) {
    return EOF;
  }

  return (int)byte;
}

ssize_t getdelim(char** line, size_t* capacity, int delimiter, FILE* stream) {
  if(!line || !capacity || !stream) { errno = EINVAL; return -1; }
  STREAM_GUARD(stream);
  size_t used = 0;
  for(;;) {
    if(!*line || used + 1 >= *capacity) {
      size_t old = *line ? *capacity : 0;
      if(old > LONG_MAX / 2) { stream_mark_error(stream,EOVERFLOW); return -1; }
      size_t size = old > 64 ? old * 2 : 128;
      char* data = realloc(*line,size);
      if(!data) { stream_mark_error(stream,ENOMEM); return -1; }
      *line = data;
      *capacity = size;
    }
    int ch = fgetc(stream);
    if(ch == EOF) {
      if(!used || ferror(stream)) { return -1; }
      break;
    }
    (*line)[used++] = (char)ch;
    if(ch == (unsigned char)delimiter) { break; }
  }
  (*line)[used] = 0;
  return (ssize_t)used;
}

ssize_t getline(char** line, size_t* capacity, FILE* stream) {
  return getdelim(line,capacity,'\n',stream);
}

int fputc(int ch, FILE* stream) {
  unsigned char byte = (unsigned char)ch;
  size_t written = fwrite(&byte, 1, 1, stream);
  if(written != 1) {
    return EOF;
  }
  return ch;
}

int putc(int ch, FILE* stream) {
  return fputc(ch, stream);
}

int putchar(int ch) {
  return fputc(ch, stdout);
}

int puts(const char* str) {
  STREAM_GUARD(stdout);
  if(fputs(str, stdout) == EOF) {
    return EOF;
  }
  return fputc('\n', stdout);
}

int getc(FILE* stream) {
  return fgetc(stream);
}

int getchar(void) {
  return fgetc(stdin);
}

char* gets(char* str) {
  (void)str;
  errno = ENOSYS;
  return NULL;
}

char* fgets(char* str, int size, FILE* stream) {
  STREAM_GUARD(stream);
  if(str == NULL || stream == NULL || size <= 0) {
    errno = EINVAL;
    return NULL;
  }

  int index = 0;
  while(index < size - 1) {
    int ch = fgetc(stream);
    if(ch == EOF) {
      if(index == 0) {
        return NULL;
      }
      break;
    }

    str[index++] = (char)ch;
    if(ch == '\n') {
      break;
    }
  }

  str[index] = '\0';
  return str;
}

int ungetc(int ch, FILE* stream) {
  STREAM_GUARD(stream);
  if(stream == NULL || ch == EOF) {
    errno = EINVAL;
    return EOF;
  }

  if(stream_orient(stream, -1) > 0 || stream->last_op != FILE_LAST_OP_READ) {
    return EOF;
  }

  if(stream->buffer_pos == 0) {
    return EOF;
  }

  stream->buffer_pos--;
  stream->buffer[stream->buffer_pos] = (unsigned char)ch;
  stream->flags &= ~FILE_FLAG_EOF;
  return ch;
}

void perror(const char *s) {
  int error = errno;
  char message[128], buffer[256];
  if(strerror_r(error,message,sizeof(message)))
    snprintf(message,sizeof(message),"Unknown error %d",error);
  if(s && *s) snprintf(buffer,sizeof(buffer),"%s: %s\n",s,message);
  else snprintf(buffer,sizeof(buffer),"%s\n",message);
  write(STDERR_FILENO,buffer,strlen(buffer));
}

typedef struct {
  unsigned long long value;
  bool               negative;
} parsed_integer_t;

static void skip_input_whitespace(const char** cursor) {
  while(**cursor != '\0' && isspace((unsigned char)**cursor)) {
    (*cursor)++;
  }
}

static int digit_value(char ch) {
  if(ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if(ch >= 'a' && ch <= 'z') {
    return ch - 'a' + 10;
  }
  if(ch >= 'A' && ch <= 'Z') {
    return ch - 'A' + 10;
  }
  return -1;
}

static int parse_integer(const char** cursor,
                         int width,
                         int base_hint,
                         bool allow_sign,
                         parsed_integer_t* out_value) {
  const char* p = *cursor;
  int         remaining = (width > 0) ? width : INT_MAX;

  if(remaining <= 0) {
    return 0;
  }

  bool negative = false;
  if(allow_sign && *p != '\0' && remaining > 0) {
    if(*p == '+' || *p == '-') {
      negative = (*p == '-');
      p++;
      remaining--;
    }
  }

  if(remaining <= 0) {
    return 0;
  }

  int base = base_hint;
  int prefix_len = 0;

  if((base == 0 || base == 16) && remaining >= 2 && p[0] == '0'
     && (p[1] == 'x' || p[1] == 'X')) {
    prefix_len = 2;
    if(base == 0) {
      base = 16;
    }
  }

  if(base == 0) {
    if(*p == '0') {
      base = 8;
    } else {
      base = 10;
    }
  }

  if(prefix_len > 0) {
    if(remaining < prefix_len) {
      return 0;
    }
    p += prefix_len;
    remaining -= prefix_len;
  }

  if(base == 16 && prefix_len == 0 && remaining >= 2 && p[0] == '0'
     && (p[1] == 'x' || p[1] == 'X')) {
    p += 2;
    remaining -= 2;
  }

  if(remaining <= 0) {
    return 0;
  }

  unsigned long long value = 0;
  int                digits = 0;

  while(remaining > 0 && *p != '\0') {
    int digit = digit_value(*p);
    if(digit < 0 || digit >= base) {
      break;
    }

    value = value * (unsigned long long)base + (unsigned long long)digit;
    p++;
    remaining--;
    digits++;
  }

  if(digits == 0) {
    return 0;
  }

  out_value->value = value;
  out_value->negative = negative;
  *cursor = p;
  return 1;
}

static int vsscanf_impl(const char* input, const char* format, va_list args) {
  const char* src = input;
  const char* fmt = format;
  int         assigned = 0;

  while(*fmt != '\0') {
    if(isspace((unsigned char)*fmt)) {
      while(isspace((unsigned char)*fmt)) {
        fmt++;
      }
      skip_input_whitespace(&src);
      continue;
    }

    if(*fmt != '%') {
      if(*src == '\0' || *src != *fmt) {
        return assigned;
      }
      src++;
      fmt++;
      continue;
    }

    fmt++;

    if(*fmt == '%') {
      if(*src == '%') {
        src++;
        fmt++;
        continue;
      }
      return assigned;
    }

    bool suppress_assignment = false;
    if(*fmt == '*') {
      suppress_assignment = true;
      fmt++;
    }

    int width = -1;
    if(isdigit((unsigned char)*fmt)) {
      width = 0;
      while(isdigit((unsigned char)*fmt)) {
        width = width * 10 + (*fmt - '0');
        fmt++;
      }
    }

    char length_mod = 0;
    if(*fmt == 'h' || *fmt == 'l') {
      length_mod = *fmt;
      fmt++;
      if(length_mod == 'l' && *fmt == 'l') {
        length_mod = 'q';
        fmt++;
      } else if(length_mod == 'h' && *fmt == 'h') {
        length_mod = 'H';
        fmt++;
      }
    }

    char conv = *fmt;
    if(conv == '\0') {
      return assigned;
    }
    fmt++;

    if(length_mod == 'l' && (conv == 's' || conv == 'c')) {
      bool word = conv == 's';
      if(word) { skip_input_whitespace(&src); }
      int limit = width > 0 ? width : (word ? INT_MAX : 1);
      wchar_t* dst = suppress_assignment ? NULL : va_arg(args, wchar_t*);
      int count = 0;
      while(count < limit && *src && !(word && isspace((unsigned char)*src))) {
        size_t used;
        uint32_t scalar;
        if(utf8_decode(src, &scalar, &used) < 0) {
          errno = EILSEQ;
          return assigned ? assigned : EOF;
        }
        if(dst) { dst[count] = scalar; }
        ++count;
        src += used;
      }
      if(!count || (!word && count != limit)) { return assigned ? assigned : EOF; }
      if(dst) {
        if(word) { dst[count] = 0; }
        ++assigned;
      }
      continue;
    }

    switch(conv) {
      case 'd':
      case 'i':
      case 'o':
      case 'u':
      case 'x':
      case 'X': {
        int base = 10;
        bool allow_sign = (conv == 'd' || conv == 'i');
        bool unsigned_conv = (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o');
        if(conv == 'o') {
          base = 8;
        } else if(conv == 'x' || conv == 'X') {
          base = 16;
        } else if(conv == 'i') {
          base = 0;
        }

        skip_input_whitespace(&src);

        parsed_integer_t parsed;
        const char*      before = src;
        if(parse_integer(&src, width, base, allow_sign, &parsed) == 0) {
          src = before;
          return assigned;
        }

        if(!suppress_assignment) {
          if(unsigned_conv) {
            unsigned long long uvalue = parsed.value;
            switch(length_mod) {
              case 'l': {
                unsigned long* out = va_arg(args, unsigned long*);
                *out = (unsigned long)uvalue;
                break;
              }
              case 'q': {
                unsigned long long* out = va_arg(args, unsigned long long*);
                *out = uvalue;
                break;
              }
              case 'h': {
                unsigned short* out = va_arg(args, unsigned short*);
                *out = (unsigned short)uvalue;
                break;
              }
              case 'H': {
                unsigned char* out = va_arg(args, unsigned char*);
                *out = (unsigned char)uvalue;
                break;
              }
              default: {
                unsigned int* out = va_arg(args, unsigned int*);
                *out = (unsigned int)uvalue;
                break;
              }
            }
          } else {
            long long sval = parsed.negative ? -(long long)parsed.value
                                             : (long long)parsed.value;
            switch(length_mod) {
              case 'l': {
                long* out = va_arg(args, long*);
                *out = (long)sval;
                break;
              }
              case 'q': {
                long long* out = va_arg(args, long long*);
                *out = sval;
                break;
              }
              case 'h': {
                short* out = va_arg(args, short*);
                *out = (short)sval;
                break;
              }
              case 'H': {
                signed char* out = va_arg(args, signed char*);
                *out = (signed char)sval;
                break;
              }
              default: {
                int* out = va_arg(args, int*);
                *out = (int)sval;
                break;
              }
            }
          }
          assigned++;
        }
        break;
      }

      case 's': {
        if(length_mod != 0) {
          return assigned;
        }

        skip_input_whitespace(&src);

        const char* start = src;
        int         max_chars = (width > 0) ? width : INT_MAX;
        int         taken = 0;

        while(*src != '\0' && !isspace((unsigned char)*src) && taken < max_chars) {
          src++;
          taken++;
        }

        if(taken == 0) {
          src = start;
          return assigned;
        }

        if(!suppress_assignment) {
          char* out = va_arg(args, char*);
          memcpy(out, start, (size_t)taken);
          out[taken] = '\0';
          assigned++;
        }
        break;
      }

      case 'c': {
        if(length_mod != 0) {
          return assigned;
        }

        int required = (width > 0) ? width : 1;
        const char* start = src;
        int copied = 0;

        if(!suppress_assignment) {
          char* out = va_arg(args, char*);
          while(copied < required && *src != '\0') {
            out[copied++] = *src++;
          }
          if(copied < required) {
            src = start;
            return assigned;
          }
          assigned++;
        } else {
          while(copied < required && *src != '\0') {
            src++;
            copied++;
          }
          if(copied < required) {
            src = start;
            return assigned;
          }
        }
        break;
      }

      case 'n': {
        ptrdiff_t consumed = src - input;

        if(!suppress_assignment) {
          switch(length_mod) {
            case 'l': {
              long* out = va_arg(args, long*);
              *out = (long)consumed;
              break;
            }
            case 'q': {
              long long* out = va_arg(args, long long*);
              *out = (long long)consumed;
              break;
            }
            case 'h': {
              short* out = va_arg(args, short*);
              *out = (short)consumed;
              break;
            }
            case 'H': {
              signed char* out = va_arg(args, signed char*);
              *out = (signed char)consumed;
              break;
            }
            default: {
              int* out = va_arg(args, int*);
              *out = (int)consumed;
              break;
            }
          }
        }
        break;
      }

      default:
        return assigned;
    }
  }

  return assigned;
}

int sscanf(const char* str, const char* format, ...) {
  if(str == NULL || format == NULL) {
    errno = EINVAL;
    return -1;
  }

  va_list args;
  va_start(args, format);
  int result = vsscanf(str, format, args);
  va_end(args);
  return result;
}

int vsscanf(const char* str, const char* format, va_list arg) {
  if(str == NULL || format == NULL) {
    errno = EINVAL;
    return -1;
  }

  va_list args_copy;
  va_copy(args_copy, arg);
  int result = vsscanf_impl(str, format, args_copy);
  va_end(args_copy);
  return result;
}

static int read_stream_into_buffer(FILE* stream,
                                   char** out_buffer,
                                   size_t* out_length) {
  size_t capacity = 256;
  char* buffer = (char*)malloc(capacity);
  if(buffer == NULL) {
    errno = ENOMEM;
    return -1;
  }

  size_t length = 0;
  bool   saw_newline = false;

  while(!saw_newline) {
    if(length + 1 >= capacity) {
      size_t new_capacity = capacity * 2;
      char* new_buffer = (char*)realloc(buffer, new_capacity);
      if(new_buffer == NULL) {
        free(buffer);
        errno = ENOMEM;
        return -1;
      }
      buffer = new_buffer;
      capacity = new_capacity;
    }

    size_t chunk = capacity - length - 1;
    size_t rc = fread(buffer + length, 1, chunk, stream);
    if(rc == 0) {
      if(ferror(stream)) {
        free(buffer);
        return -1;
      }
      break;
    }

    length += (size_t)rc;
    buffer[length] = '\0';

    if(memchr(buffer + (length - (size_t)rc), '\n', (size_t)rc) != NULL) {
      saw_newline = true;
    }
  }

  buffer[length] = '\0';

  if(length == 0) {
    free(buffer);
    return 1;
  }

  *out_buffer = buffer;
  *out_length = length;
  return 0;
}

int vscanf(const char* format, va_list arg) {
  if(format == NULL) {
    errno = EINVAL;
    return -1;
  }

  char* buffer = NULL;
  size_t length = 0;
  int rc = read_stream_into_buffer(stdin, &buffer, &length);
  if(rc == 1) {
    return EOF;
  }
  if(rc < 0) {
    return -1;
  }

  va_list args_copy;
  va_copy(args_copy, arg);
  int result = vsscanf_impl(buffer, format, args_copy);
  va_end(args_copy);
  free(buffer);
  return result;
}

int scanf(const char* format, ...) {
  va_list args;
  va_start(args, format);
  int result = vscanf(format, args);
  va_end(args);
  return result;
}

int vfscanf(FILE* stream, const char* format, va_list arg) {
  STREAM_GUARD(stream);
  if(stream == NULL || format == NULL) {
    errno = EINVAL;
    return -1;
  }

  char* buffer = NULL;
  size_t length = 0;
  int rc = read_stream_into_buffer(stream, &buffer, &length);
  if(rc == 1) {
    return EOF;
  }
  if(rc < 0) {
    return -1;
  }

  va_list args_copy;
  va_copy(args_copy, arg);
  int result = vsscanf_impl(buffer, format, args_copy);
  va_end(args_copy);
  free(buffer);
  return result;
}

int fscanf(FILE* stream, const char* format, ...) {
  va_list args;
  va_start(args, format);
  int result = vfscanf(stream, format, args);
  va_end(args);
  return result;
}
