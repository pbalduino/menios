#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int write_failure, rename_failure, allocation_failure, interrupted;
static int write_budget = -1, close_failure;
static ssize_t test_write(int fd, const void* data, size_t length) {
  if(interrupted) { interrupted = 0; errno = EINTR; return -1; }
  if(write_budget == 0) { errno = ENOSPC; return -1; }
  if(write_budget > 0) { write_budget--; }
  if(write_failure == 1) { errno = ENOSPC; return -1; }
  if(write_failure == 2) { return 0; }
  return write(fd, data, length > 3 ? 3 : length);
}
static int test_rename(const char* source, const char* target) {
  if(rename_failure) { errno = EIO; return -1; }
  return rename(source, target);
}
static void* test_malloc(size_t size) { return allocation_failure ? NULL : malloc(size); }
static int test_close(int fd) {
  int rc = close(fd);
  if(close_failure) { close_failure = 0; errno = EIO; return -1; }
  return rc;
}
#define close test_close
#define write test_write
#define rename test_rename
#define malloc test_malloc
#include "../app/moe/storage.c"
#undef close
#undef write
#undef rename
#undef malloc
static moe_buffer_t buffer;
static void create(const char* path, const char* contents, size_t length) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600); assert(fd >= 0);
  assert(write(fd, contents, length) == (ssize_t)length); assert(close(fd) == 0);
}
static void check(const char* path, const char* expected) {
  char data[100] = {0}; int fd = open(path, O_RDONLY); assert(fd >= 0);
  assert(read(fd, data, sizeof(data)) == (ssize_t)strlen(expected)); close(fd);
  assert(!memcmp(data, expected, strlen(expected)));
}
int main(void) {
  char directory[] = "/tmp/menios-moe-test-XXXXXX", backup[MOE_PATH_MAX] = {0};
  assert(mkdtemp(directory)); assert(chdir(directory) == 0);
  create("file", "one\ntwo", 7);
  assert(moe_load(&buffer, "file") == 0); assert(buffer.length == 7);
  interrupted = 1; assert(moe_save(&buffer, "file", backup) == 0); check("file", "one\ntwo");
  check(backup, "one\ntwo");
  assert(moe_key(&buffer, 'x', 3));
  for(int failure = 1; failure <= 2; failure++) {
    write_failure = failure; assert(moe_save(&buffer, "file", backup) < 0);
    check("file", "one\ntwo"); assert(moe_dirty(&buffer)); assert(buffer.undo_valid);
  }
  write_failure = 0; write_budget = 1;
  assert(moe_save(&buffer, "file", backup) < 0); check("file", "one\ntwo");
  assert(moe_dirty(&buffer)); write_budget = -1;
  char* scratch = malloc(MOE_MAX_FILE + 1); assert(scratch);
  int fd = open("close-failure", O_WRONLY | O_CREAT | O_EXCL, 0600); assert(fd >= 0);
  close_failure = 1;
  assert(verified_write(fd, "close-failure", "complete", 8, scratch) < 0); free(scratch);
  write_failure = 0; allocation_failure = 1; assert(moe_save(&buffer, "file", backup) < 0);
  allocation_failure = 0; rename_failure = 1; assert(moe_save(&buffer, "file", backup) < 0);
  check(backup, "one\ntwo"); check("file", "one\ntwo"); assert(moe_dirty(&buffer));
  rename_failure = 0; assert(moe_save(&buffer, "file", backup) == 0); check("file", "xone\ntwo");
  assert(!moe_dirty(&buffer));
  create("file", "changed", 7); assert(moe_save(&buffer, "file", backup) < 0); assert(errno == EBUSY);
  check("file", "changed");
  create("empty", "", 0); assert(moe_load(&buffer, "empty") == 0);
  assert(moe_save(&buffer, "empty", backup) == 0); check("empty", "");
  create("newline", "x\n", 2); assert(moe_load(&buffer, "newline") == 0);
  assert(moe_save(&buffer, "newline", backup) == 0); check("newline", "x\n");
  assert(moe_load(&buffer, "new") == 0); assert(!buffer.exists);
  assert(moe_save(&buffer, "new", backup) == 0); check("new", "");
  assert(moe_load(&buffer, "missing/child") == 0); assert(moe_save(&buffer, "missing/child", backup) < 0);
  create("binary", "x\0y", 3); assert(moe_load(&buffer, "binary") < 0);
  create("crlf", "x\r\n", 3); assert(moe_load(&buffer, "crlf") < 0);
  assert(moe_load(&buffer, ".") < 0);
  char* huge = malloc(MOE_MAX_FILE + 1); assert(huge); memset(huge, '\n', MOE_MAX_FILE + 1);
  create("huge", huge, MOE_MAX_FILE + 1); assert(moe_load(&buffer, "huge") < 0); free(huge);
  puts("moe: save failures, short writes, backups, conflicts and file preservation passed");
}
