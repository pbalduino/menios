#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int copy_error(const char* operation, const char* path) {
  fprintf(stderr, "cat: %s error on %s: %s\n", operation, path, strerror(errno));
  return -1;
}

static int copy_fd(int fd, const char* path) {
  char buffer[512];
  while(1) {
    ssize_t rc = read(fd, buffer, sizeof(buffer));
    if(rc < 0) {
      if(errno == EINTR) {
        continue;
      }
      return copy_error("read", path);
    }
    if(rc == 0) {
      break;
    }
    size_t offset = 0;
    while(offset < (size_t)rc) {
      ssize_t written = write(STDOUT_FILENO, buffer + offset, (size_t)rc - offset);
      if(written < 0) {
        if(errno == EINTR) {
          continue;
        }
        return copy_error("write", "standard output");
      }
      if(written == 0) {
        errno = EIO;
        return copy_error("write", "standard output");
      }
      offset += (size_t)written;
    }
  }
  return 0;
}

int main(int argc, char** argv) {
  if(argc <= 1) {
    return (copy_fd(STDIN_FILENO, "standard input") < 0) ? 1 : 0;
  }

  int exit_code = 0;
  for(int i = 1; i < argc; i++) {
    const char* path = argv[i];
    if(path == NULL) {
      continue;
    }
    int fd = open(path, O_RDONLY);
    if(fd < 0) {
      fprintf(stderr, "cat: unable to open %s: ", path);
      perror(NULL);
      exit_code = 1;
      continue;
    }
    if(copy_fd(fd, path) < 0) {
      exit_code = 1;
    }
    if(fd > STDERR_FILENO) {
      close(fd);
    }
  }

  return exit_code;
}
