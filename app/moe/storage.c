#include "storage.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_file(const char* path, char* data, size_t* length) {
  int fd = open(path, O_RDONLY);
  if(fd < 0) { return -1; }
  struct stat st;
  if(fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
    close(fd); errno = EINVAL; return -1;
  }
  size_t used = 0;
  for(;;) {
    ssize_t n = read(fd, data + used, MOE_MAX_FILE + 1 - used);
    if(n < 0 && errno == EINTR) { continue; }
    if(n < 0) { int err = errno; close(fd); errno = err; return -1; }
    if(!n) { break; }
    used += (size_t)n;
    if(used > MOE_MAX_FILE) { close(fd); errno = EFBIG; return -1; }
  }
  if(close(fd) < 0) { return -1; }
  *length = used;
  return 0;
}

int moe_load(moe_buffer_t* b, const char* path) {
  size_t length = 0;
  if(read_file(path, b->text, &length) < 0) {
    if(errno != ENOENT) { return -1; }
    b->exists = false;
  } else {
    if(!moe_valid(b->text, length)) { errno = EINVAL; return -1; }
    b->exists = true;
  }
  b->cursor = 0;
  b->length = b->saved_length = length;
  b->text[length] = 0;
  memcpy(b->saved, b->text, length);
  b->undo_valid = false;
  return 0;
}

static int write_full(int fd, const char* data, size_t length) {
  while(length) {
    ssize_t n = write(fd, data, length);
    if(n < 0 && errno == EINTR) { continue; }
    if(n <= 0) { if(!n) { errno = EIO; } return -1; }
    data += n;
    length -= (size_t)n;
  }
  return 0;
}

static int sibling(const char* path, const char* kind, char result[MOE_PATH_MAX]) {
  for(unsigned i = 0; i < 100; i++) {
    int n = snprintf(result, MOE_PATH_MAX, "%s.moe%u.%s", path, i, kind);
    if(n < 0 || n >= MOE_PATH_MAX) { errno = ENAMETOOLONG; return -1; }
    int fd = open(result, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if(fd >= 0 || errno != EEXIST) { return fd; }
  }
  errno = EEXIST;
  return -1;
}

static int verified_write(int fd, const char* path, const char* data, size_t length, char* scratch) {
  int rc = write_full(fd, data, length), err = errno;
  if(close(fd) < 0 && rc == 0) { rc = -1; err = errno; }
  if(rc < 0) { errno = err; return -1; }
  size_t check = 0;
  if(read_file(path, scratch, &check) < 0) { return -1; }
  if(check != length || memcmp(scratch, data, length)) { errno = EIO; return -1; }
  return 0;
}

int moe_save(moe_buffer_t* b, const char* path, char backup[MOE_PATH_MAX]) {
  /* A separate scratch buffer keeps undo and unsaved data intact on every error path. */
  char* scratch = malloc(MOE_MAX_FILE + 1);
  if(!scratch) { errno = ENOMEM; return -1; }
  int rc = -1, fd = -1;
  char temporary[MOE_PATH_MAX] = {0}, previous[MOE_PATH_MAX] = {0};
  size_t length = 0;
  if(b->exists) {
    if(read_file(path, scratch, &length) < 0) { goto done; }
    if(length != b->saved_length || memcmp(scratch, b->saved, length)) { errno = EBUSY; goto done; }
    /* Check mount/file write permissions without truncating the original. */
    fd = open(path, O_WRONLY);
    if(fd < 0) { goto done; }
    if(close(fd) < 0) { goto done; }
  } else {
    struct stat st;
    if(stat(path, &st) == 0) { errno = EEXIST; goto done; }
    if(errno != ENOENT) { goto done; }
  }
  fd = sibling(path, "tmp", temporary);
  if(fd < 0) { temporary[0] = 0; goto done; }
  if(verified_write(fd, temporary, b->text, b->length, scratch) < 0) { goto done; }
  if(b->exists) {
    fd = sibling(path, "bak", previous);
    if(fd < 0) { goto done; }
    if(verified_write(fd, previous, b->saved, b->saved_length, scratch) < 0) {
      int err = errno; unlink(previous); errno = err; goto done;
    }
    memcpy(backup, previous, strlen(previous) + 1);
  }
  /* FAT32 replacement is not crash-atomic. A verified backup remains on disk. */
  if(rename(temporary, path) < 0) { goto done; }
  temporary[0] = 0;
  memcpy(b->saved, b->text, b->length);
  b->saved_length = b->length;
  b->exists = true;
  rc = 0;
done: {
    int err = errno;
    if(temporary[0]) { unlink(temporary); }
    free(scratch);
    errno = err;
    return rc;
  }
}
