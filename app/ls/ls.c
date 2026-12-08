#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <menios/syscall.h>
#include <menios/syscall_user.h>

static const char* find_env_value(char** envp, const char* key) {
  if(envp == NULL || key == NULL) {
    return NULL;
  }
  size_t key_len = strlen(key);
  for(size_t i = 0; envp[i] != NULL; i++) {
    const char* entry = envp[i];
    if(strncmp(entry, key, key_len) == 0 && entry[key_len] == '=') {
      return entry + key_len + 1;
    }
  }
  return NULL;
}

static bool normalize_path(const char* base, const char* path, char* out, size_t capacity) {
  if(path != NULL && path[0] == '/') {
    size_t len = strlen(path);
    if(len + 1 > capacity) {
      return false;
    }
    memcpy(out, path, len + 1);
    return true;
  }

  const char* root = (base != NULL && base[0] != '\0') ? base : "/";
  size_t base_len = strlen(root);
  size_t path_len = (path != NULL) ? strlen(path) : 0;
  bool need_slash = (path_len > 0 && base_len > 0 && root[base_len - 1] != '/');

  size_t total = base_len + (need_slash ? 1 : 0) + path_len;
  if(total + 1 > capacity) {
    return false;
  }

  memcpy(out, root, base_len);
  size_t pos = base_len;
  if(need_slash) {
    out[pos++] = '/';
  }
  if(path_len > 0) {
    memcpy(out + pos, path, path_len);
    pos += path_len;
  }
  out[pos] = '\0';
  return true;
}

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

static int print_entries(const char* buffer, size_t length, bool unsorted) {
  if(unsorted) { return write_all(buffer, length); }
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
  qsort(entries, count, sizeof(entries[0]), compare_entries);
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

static int list_directory(const char* path, bool unsorted) {
  static char buffer[4096];
  long rc = __menios_syscall3(SYS_LISTDIR, (long)path, (long)buffer, (long)sizeof(buffer) - 1);
  if(rc < 0) {
    fprintf(stderr, "ls: unable to list directory %s\n", path);
    return 1;
  }
  if(rc > 0) {
    if(print_entries(buffer, (size_t)rc, unsorted) < 0) {
      perror("ls");
      return 1;
    }
  }
  return 0;
}

int main(int argc, char** argv, char** envp) {
  const char* cwd = find_env_value(envp, "PWD");
  if(cwd == NULL || cwd[0] == '\0') {
    cwd = "/";
  }

  char path_buffer[256];
  const char* target = NULL;
  bool unsorted = false, options = true;
  for(int i = 1; i < argc; i++) {
    if(options && strcmp(argv[i], "--") == 0) { options = false; continue; }
    if(options && strcmp(argv[i], "-U") == 0) { unsorted = true; continue; }
    if((options && argv[i][0] == '-' && argv[i][1]) || target != NULL) {
      fprintf(stderr, "usage: ls [-U] [--] [DIR]\n");
      return 1;
    }
    target = argv[i];
  }
  if(target == NULL) { target = cwd; }

  if(!normalize_path(cwd, target, path_buffer, sizeof(path_buffer))) {
    fprintf(stderr, "ls: path too long\n");
    return 1;
  }

  return list_directory(path_buffer, unsorted);
}
