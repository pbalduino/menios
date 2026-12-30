// This executable also exercises empty hook ranges.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int check(const char* mode, int code, const char* trace, const char* buffered) {
  int p[2];
  if(pipe(p)) { return 1; }
  pid_t child = fork();
  if(!child) {
    close(p[0]);
    if(dup2(p[1], 1) < 0) { _exit(121); }
    close(p[1]);
    char* args[] = {"/bin/elf_hooks", (char*)mode, NULL};
    char* env[] = {"LIFECYCLE=ready", NULL};
    execve(args[0], args, env);
    _exit(122);
  }
  close(p[1]);
  // The trace fits in one pipe buffer. Reap the child to release its descriptors.
  int status = 0;
  if(child < 0 || waitpid(child, &status, 0) != child) { close(p[0]); return 1; }
  char bytes[128] = {0};
  size_t used = 0;
  ssize_t n;
  while(used < sizeof(bytes) - 1 && (n = read(p[0], bytes + used, sizeof(bytes) - 1 - used)) != 0) {
    if(n < 0) { if(errno == EINTR) { continue; } return 1; }
    used += n;
  }
  close(p[0]);
  if(!WIFEXITED(status) ||
     WEXITSTATUS(status) != code || strcmp(bytes, trace)) {
    printf("ELF_FAIL %s status=%x trace=%s\n", mode, status, bytes);
    return 1;
  }
  int fd = open("/tmp/elf-exit-output", O_RDONLY);
  if(fd < 0) { return 1; }
  char file_bytes[4] = {0};
  n = read(fd, file_bytes, sizeof(file_bytes));
  close(fd);
  return n != (ssize_t)strlen(buffered) || memcmp(file_bytes, buffered, strlen(buffered));
}

int main(void) {
  const char* normal = "PABCMYRXHcbaSD";
  if(check("return", 37, normal, "hd") || check("exit", 38, normal, "hd") ||
     check("concurrent", 37, normal, "hd") || check("recursive", 44, "PABCMY", "") ||
     check("immediate", 41, "PABCM", "") || check("last-thread", 0, "PABCM", "") ||
     check("fork", 37, "PABCMFYRXHcbaSD", "hd") || check("exec", 37, "PABCMPABCMYRXHcbaSD", "hd")) {
    return 1;
  }
  puts("ELF_LIFECYCLE_OK");
  return 0;
}
