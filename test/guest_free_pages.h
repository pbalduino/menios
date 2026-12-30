#ifndef MENIOS_TEST_GUEST_FREE_PAGES_H
#define MENIOS_TEST_GUEST_FREE_PAGES_H

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static long free_pages(void) {
  char buffer[256];
  int fd = open("/proc/meminfo", O_RDONLY);
  if(fd < 0) { return -1; }
  ssize_t size = read(fd, buffer, sizeof(buffer) - 1);
  close(fd);
  if(size <= 0) { return -1; }
  buffer[size] = 0;
  const char prefix[] = "free_pages: ";
  const char* field = strstr(buffer, prefix);
  if(!field) { return -1; }
  const char* value = field + sizeof(prefix) - 1;
  char* end;
  long pages = strtol(value, &end, 10);
  return end != value && *end == '\n' ? pages : -1;
}

#endif
