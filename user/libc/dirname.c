#include <libgen.h>
#include <string.h>

char *dirname(char *path) {
  if (!path || !*path) return ".";
  size_t length = strlen(path);
  while (length && path[length - 1] == '/') --length;
  if (!length) return "/";
  while (length && path[length - 1] != '/') --length;
  if (!length) return ".";
  while (length > 1 && path[length - 1] == '/') --length;
  path[length] = '\0';
  return path;
}
