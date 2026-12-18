#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
  int fd = open("/proc/hardware", O_RDONLY);
  if(fd < 0) { perror("lsh: /proc/hardware"); return 1; }
  char buf[512];
  ssize_t n;
  while((n = read(fd, buf, sizeof(buf))) != 0) {
    if(n < 0) {
      if(errno == EINTR) { continue; }
      perror("lsh: read");
      close(fd);
      return 1;
    }
    for(ssize_t pos = 0; pos < n;) {
      ssize_t written = write(STDOUT_FILENO, buf + pos, (size_t)(n - pos));
      if(written < 0 && errno == EINTR) { continue; }
      if(written <= 0) {
        if(written == 0) { errno = EIO; }
        perror("lsh: write");
        close(fd);
        return 1;
      }
      pos += written;
    }
  }
  return close(fd) < 0;
}
