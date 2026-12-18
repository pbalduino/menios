#include <stdbool.h>
#include <limits.h>
#include <time.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <menios/syscall.h>
#include <menios/syscall_user.h>

typedef struct {
  const char* name;
  size_t length;
} entry_t;

static int compare_entries(const void* left, const void* right) {
  const entry_t* a = left;
  const entry_t* b = right;
  size_t alen = a->length, blen = b->length;
  if(alen && a->name[alen - 1] == '/') { alen--; }
  if(blen && b->name[blen - 1] == '/') { blen--; }
  size_t common = alen < blen ? alen : blen;
  int result = memcmp(a->name, b->name, common);
  return result ? result : (alen > blen) - (alen < blen);
}

static int write_all(const char* data, size_t size) {
  while(size) {
    ssize_t written = write(STDOUT_FILENO, data, size);
    if(written < 0 && errno == EINTR) { continue; }
    if(written <= 0) { return -1; }
    data += written;
    size -= (size_t)written;
  }
  return 0;
}

static int print_details(const char* path, const char* name, size_t length) {
  struct stat st;
  struct tm local;
  char stamp[32], info[128];
  if(lstat(path, &st) || !localtime_r(&st.st_mtime, &local) ||
     !strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local)) { return -1; }
  int n = snprintf(info, sizeof(info), "%04o %u %u %lld %s ",
                   (unsigned)(st.st_mode & 07777), (unsigned)st.st_uid, (unsigned)st.st_gid,
                   (long long)st.st_size, stamp);
  if(n < 0 || (size_t)n >= sizeof(info) || write_all(info, (size_t)n) ||
     write_all(name, length)) { return -1; }
  return write_all("\n", 1);
}

static int print_entries(const char* buffer, size_t length, bool unsorted, const char* details_dir) {
  if(unsorted && !details_dir) { return write_all(buffer, length); }
  /* Each nonempty entry consumes at least a name byte and a newline. */
  static entry_t entries[2048];
  size_t count = 0;
  for(size_t start = 0; start < length;) {
    size_t end = start;
    while(end < length && buffer[end] != '\n') { end++; }
    if(count == sizeof(entries) / sizeof(entries[0])) { return -1; }
    entries[count++] = (entry_t){buffer + start, end - start};
    start = end + 1;
  }
  if(!unsorted) { qsort(entries, count, sizeof(entries[0]), compare_entries); }
  if(details_dir) {
    for(size_t i = 0; i < count; ++i) {
      char path[PATH_MAX];
      size_t len = entries[i].length;
      if(len && entries[i].name[len-1] == '/') { --len; }
      size_t prefix = strlen(details_dir);
      if(prefix + 2 + len > sizeof(path)) { errno = ENAMETOOLONG; return -1; }
      memcpy(path, details_dir, prefix);
      path[prefix++] = '/';
      memcpy(path + prefix, entries[i].name, len);
      path[prefix + len] = 0;
      if(print_details(path, entries[i].name, entries[i].length)) { return -1; }
    }
    return 0;
  }
  static char sorted[4096];
  size_t used = 0;
  for(size_t i = 0; i < count; i++) {
    if(entries[i].length + 1 > sizeof(sorted) - used) { return -1; }
    memcpy(sorted + used, entries[i].name, entries[i].length);
    used += entries[i].length;
    sorted[used++] = '\n';
  }
  return write_all(sorted, used);
}

static int list_directory(const char* path, bool unsorted, bool details) {
  static char buffer[4096];
  long rc = __menios_syscall3(SYS_LISTDIR, (long)path, (long)buffer, (long)sizeof(buffer) - 1);
  if(rc < 0) {
    fprintf(stderr, "ls: unable to list directory %s\n", path);
    return 1;
  }
  if(rc > 0) {
    if(print_entries(buffer, (size_t)rc, unsorted, details ? path : NULL) < 0) {
      perror("ls");
      return 1;
    }
  }
  return 0;
}

int main(int argc, char** argv) {
  const char* target = NULL;
  bool unsorted = false, options = true, details = false;
  for(int i = 1; i < argc; i++) {
    if(options && strcmp(argv[i], "--") == 0) { options = false; continue; }
    if(options && strcmp(argv[i], "-l") == 0) { details = true; continue; }
    if(options && strcmp(argv[i], "-U") == 0) { unsorted = true; continue; }
    if((options && argv[i][0] == '-' && argv[i][1]) || target != NULL) {
      fprintf(stderr, "usage: ls [-l] [-U] [--] [PATH]\n");
      return 1;
    }
    target = argv[i];
  }
  if(target == NULL) { target = "."; }
  if(!*target) { errno = ENOENT; perror("ls: empty path"); return 1; }

  struct stat info;
  if(stat(target,&info) < 0 && lstat(target,&info) < 0) {
    perror(target);
    return 1;
  }
  if(S_ISDIR(info.st_mode)) { return list_directory(target,unsorted,details); }
  size_t length = strlen(target);
  if(target[length-1] == '/') { errno = ENOTDIR; perror(target); return 1; }
  if(details) {
    if(print_details(target, target, length)) { perror(target); return 1; }
    return 0;
  }
  if(write_all(target,length) < 0 || write_all("\n",1) < 0) {
    perror("ls");
    return 1;
  }
  return 0;
}
