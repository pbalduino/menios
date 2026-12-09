#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>

#define PAGE 4096
static volatile unsigned char bss[4 * PAGE];
static unsigned char file_data[2 * PAGE + 17];
static int failures;
__attribute__((noinline)) static int stack_probe(void) {
  volatile unsigned char pages[12 * PAGE];
  pages[0] = 17;
  pages[8 * PAGE] = 23;
  pages[4 * PAGE] = 31;
  return pages[0] == 17 && pages[8 * PAGE] == 23 && pages[4 * PAGE] == 31;
}
static void check(int ok, const char* name) {
  printf("VM_CASE %s %s\n", ok ? "PASS" : "FAIL", name);
  if(!ok) { failures++; }
}
static int wait_code(pid_t pid, int code) {
  int status = 0;
  return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == code;
}
static int fault_case(unsigned char* p, int kind) {
  pid_t pid = fork();
  if(pid == 0) {
    if(kind == 0) { *(volatile unsigned char*)p = 1; }
    else if(kind == 1) { volatile unsigned char v = *p; (void)v; }
    else { ((void (*)(void))p)(); }
    _exit(99);
  }
  int status = 0;
  return pid > 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV;
}
static void file_case(const char* path) {
  for(size_t i = 0; i < sizeof(file_data); i++) {
    file_data[i] = (unsigned char)(i * 7 + 3);
  }
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  check(fd >= 0, "file-create");
  if(fd < 0) { return; }
  check(write(fd, file_data, sizeof(file_data)) == (ssize_t)sizeof(file_data), "file-write");
  check(lseek(fd, 3, SEEK_SET) == 3, "file-seek");
  unsigned char* p = mmap(NULL, PAGE + 17, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, PAGE);
  check(p != MAP_FAILED, "private-file-mmap");
  check(lseek(fd, 0, SEEK_CUR) == 3, "mmap-preserves-file-offset");
  close(fd);
  if(p == MAP_FAILED) { unlink(path); return; }
  pid_t pid = fork();
  if(pid == 0) {
    int ok = memcmp(p, file_data + PAGE, PAGE + 17) == 0 && p[PAGE + 17] == 0;
    p[0] = 0xff;
    _exit(ok ? 0 : 1);
  }
  check(wait_code(pid, 0), "untouched-file-map-after-close-and-fork");
  check(memcmp(p, file_data + PAGE, PAGE + 17) == 0, "private-file-bytes");
  check(p[PAGE + 17] == 0 && p[2 * PAGE - 1] == 0, "file-tail-zero");
  p[0] = 0;
  fd = open(path, O_RDONLY);
  unsigned char original = 0;
  if(fd >= 0) { lseek(fd, PAGE, SEEK_SET); read(fd, &original, 1); close(fd); }
  check(original == file_data[PAGE], "private-writes-do-not-change-file");
  check(munmap(p, PAGE + 17) == 0, "file-unmap");
  unlink(path);
}
int main(void) {
  check(stack_probe(), "sparse-stack-growth");
  check(bss[0] == 0 && bss[3 * PAGE] == 0, "elf-bss-zero");
  // Use an untouched ELF BSS page directly as a syscall output buffer.
  int zero = open("/dev/zero", O_RDONLY);
  check(zero >= 0 && read(zero, (void*)(bss + PAGE), PAGE) == PAGE, "copy-to-untouched-bss");
  if(zero >= 0) { close(zero); }
  size_t length = 64 * 1024 * 1024;
  unsigned char* p = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  check(p != MAP_FAILED, "large-anonymous-reservation");
  if(p == MAP_FAILED) { goto done; }
  check(p[20 * PAGE] == 0 && p[2 * PAGE] == 0, "sparse-zero-fill");
  p[20 * PAGE] = 42;
  pid_t pid = fork();
  if(pid == 0) {
    int ok = p[20 * PAGE] == 42 && p[10 * PAGE] == 0;
    p[20 * PAGE] = 7;
    _exit(ok ? 0 : 1);
  }
  check(wait_code(pid, 0) && p[20 * PAGE] == 42 && p[10 * PAGE] == 0, "sparse-private-fork");
  check(fault_case(p - 1, 0), "lower-guard-sigsegv");
  check(fault_case(p + length, 0), "upper-guard-sigsegv");
  p[0] = 0xc3; // A return instruction; executing this RW page must fault.
  check(fault_case(p, 2), "nx-after-write-sigsegv");
  check(munmap(p, length) == 0, "sparse-unmap");
  p = mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
  check(p != MAP_FAILED, "readonly-reservation");
  if(p != MAP_FAILED) {
    check(p[0] == 0 && fault_case(p, 0), "readonly-after-read-sigsegv");
    zero = open("/dev/zero", O_RDONLY);
    check(zero >= 0 && read(zero, p, 1) == -1, "kernel-copy-rejects-readonly-page");
    if(zero >= 0) { close(zero); }
    munmap(p, PAGE);
  }
  p = mmap(NULL, PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  check(p != MAP_FAILED && fault_case(p, 1), "prot-none-sigsegv");
  if(p != MAP_FAILED) { munmap(p, PAGE); }
  file_case("/tmp/vm-check");
  file_case("/home/vm-check");
done:
  printf("VM_CHECK %s failures=%d\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
