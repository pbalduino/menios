#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
static char output[8192];
static size_t output_length;
static int write_mode;
static const char* enumeration = "zeta\nalpha\nBeta\n";
static char listed_path[256];
static long fake_listdir(long number, long path, long buffer, long capacity) {
  (void)number;
  strcpy(listed_path, (const char*)path);
  assert(strlen(enumeration) < (size_t)capacity);
  strcpy((char*)buffer, enumeration);
  return strlen(enumeration);
}
static ssize_t fake_write(int fd, const void* data, size_t length) {
  (void)fd;
  if(write_mode == 1) { write_mode = 0; errno = EINTR; return -1; }
  if(write_mode == 2) { return 0; }
  if(length > 2) { length = 2; }
  memcpy(output + output_length, data, length);
  output_length += length;
  output[output_length] = 0;
  return length;
}
#define MENIOS_INCLUDE_MENIOS_SYSCALL_USER_H
#define __menios_syscall3 fake_listdir
#define write fake_write
#define main ls_main
#include "../app/ls/ls.c"
#undef main
#undef write
static void check(int argc, char** argv, const char* expected, const char* path) {
  char* env[] = {"PWD=/home", NULL};
  output_length = 0; output[0] = 0;
  assert(ls_main(argc, argv, env) == 0);
  assert(strcmp(output, expected) == 0);
  assert(strcmp(listed_path, path) == 0);
}
int main(void) {
  char* normal[] = {"ls", NULL};
  char* ordered[] = {"ls", "-U", NULL};
  char* directory[] = {"ls", "dir", NULL};
  char* rawdir[] = {"ls", "-U", "dir", NULL};
  check(1, normal, "Beta\nalpha\nzeta\n", "/home");
  check(2, ordered, enumeration, "/home");
  check(2, directory, "Beta\nalpha\nzeta\n", "/home/dir");
  check(3, rawdir, enumeration, "/home/dir");
  enumeration = "a-\na/\nproc/\n../\n./\n";
  check(1, normal, "./\n../\na/\na-\nproc/\n", "/home");
  write_mode = 1;
  check(2, ordered, enumeration, "/home");
  enumeration = "";
  check(1, normal, "", "/home");
  assert(print_entries("a\n", 2, false) == 0);
  write_mode = 2;
  assert(print_entries("a\n", 2, false) == -1);
  puts("ls: ordering, paths, suffixes, empty listings and short writes passed");
  return 0;
}
