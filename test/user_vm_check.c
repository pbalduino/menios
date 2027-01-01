#include <stdio.h>
#include <errno.h>
#include <dirent.h>
#include <pthread.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <menios/fb.h>
#include <menios/image.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <kernel/vm_layout.h>
#include "guest_free_pages.h"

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
// More orphans than process slots can only complete if init reaps them.
static int orphan_reaping(void) {
  const struct timespec poll_interval = {.tv_nsec = 125000000};
  for(unsigned i = 0; i < 20; i++) {
    pid_t parent = fork();
    if(parent == 0) {
      pid_t child = fork();
      if(child == 0) { _exit(23); }
      _exit(child > 0 ? 7 : 1);
    }
    if(!wait_code(parent, 7)) { return 0; }
    nanosleep(&poll_interval, NULL);
  }
  return 1;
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
static int image_mappings(void) {
  const char* path = "/tmp/vm-image";
  int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0755);
  unsigned char sample[] = {0x31, 0x72, 0xff};
  if(fd < 0 || fchmod(fd, 0755) || lseek(fd, PAGE, SEEK_SET) != PAGE ||
     write(fd, sample, sizeof(sample)) != sizeof(sample)) { return 0; }
  menios_image_segment_t parts[] = {
    {.offset=0, .memory_size=PAGE, .file_size=1, .prot=PROT_READ | PROT_EXEC},
    {.offset=2*PAGE, .memory_size=PAGE, .file_offset=PAGE, .file_size=2, .prot=PROT_READ | PROT_WRITE}
  };
  size_t span = 3 * PAGE;
  unsigned char* a = menios_map_image(fd, NULL, span, 4*PAGE, parts, 2);
  unsigned char* b = menios_map_image(fd, NULL, span, 4*PAGE, parts, 2);
  int ok = a != MAP_FAILED && b != MAP_FAILED && a != b &&
           menios_map_image(fd, a, span, 4*PAGE, parts, 2) == MAP_FAILED && errno == EEXIST;
  if(ok) {
    ok = !munmap(b, span) && menios_map_image(fd, b, span, 4*PAGE, parts, 2) == b;
  }
  close(fd);
  unlink(path);
  if(ok) {
    ok = a[2*PAGE] == sample[0] && b[2*PAGE+1] == sample[1] && b[2*PAGE+2] == 0 &&
         fault_case(a - PAGE, 1) && fault_case(a + PAGE, 1) &&
         !mprotect(a + 2*PAGE, PAGE, PROT_READ) && fault_case(a + 2*PAGE, 0);
  }
  if(a != MAP_FAILED) { munmap(a, span); }
  if(b != MAP_FAILED) { munmap(b, span); }
  return ok;
}

struct permission_change {
  volatile unsigned char* page;
  unsigned stage;
};

static void* read_after_revoke(void* arg) {
  struct permission_change* change = arg;
  unsigned char before = *change->page;
  __atomic_store_n(&change->stage, 1, __ATOMIC_RELEASE);
  while(__atomic_load_n(&change->stage, __ATOMIC_ACQUIRE) != 2) { asm volatile("pause"); }
  return (void*)(uintptr_t)(before + *change->page);
}

static int sibling_protection(void) {
  pid_t child = fork();
  if(!child) {
    struct permission_change change = {
      .page = mmap(NULL, PAGE, PROT_READ|PROT_WRITE, MAP_ANON|MAP_PRIVATE, -1, 0)
    };
    if(change.page == MAP_FAILED) { _exit(1); }
    *change.page = 7;
    pthread_t reader;
    if(pthread_create(&reader,NULL,read_after_revoke,&change)) { _exit(2); }
    while(!__atomic_load_n(&change.stage,__ATOMIC_ACQUIRE)) { asm volatile("pause"); }
    if(mprotect((void*)change.page,PAGE,PROT_NONE)) { _exit(3); }
    __atomic_store_n(&change.stage,2,__ATOMIC_RELEASE);
    pthread_join(reader,NULL);
    _exit(4);
  }
  int status;
  return child > 0 && waitpid(child,&status,0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV;
}

static int private_protections(void) {
  size_t page = getpagesize();
  if(page != PAGE) { return 0; }
  unsigned char* p = mmap(NULL, 3 * page, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
  if(p == MAP_FAILED) { return 0; }
  p[page] = 61;
  int ok = mprotect(p + page, page + 1, PROT_NONE) == 0 &&
           fault_case(p + page, 1) && fault_case(p + 2 * page, 0) &&
           mprotect(p + page, page, PROT_READ) == 0 && p[page] == 61 &&
           fault_case(p + page, 0) && mprotect(p, 3 * page, PROT_READ | PROT_WRITE) == 0;
  if(ok) { p[page]++; ok = p[page] == 62 && p[2 * page] == 0; }
  return munmap(p, 3 * page) == 0 && ok;
}

static int shared_surface_permissions(void) {
  int fd = shm_open("/vm-surface-permissions", O_CREAT | O_EXCL | O_RDWR, 0600);
  if(fd < 0 || shm_unlink("/vm-surface-permissions") || ftruncate(fd, 2 * PAGE)) { return 0; }
  unsigned char* rw = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, PAGE);
  unsigned char* ro = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, PAGE);
  close(fd);
  if(rw == MAP_FAILED || ro == MAP_FAILED) { return 0; }
  rw[0] = 0xc3; // x86 ret, so the execution test distinguishes NX from an invalid opcode.
  int ok = ro[0] == rw[0] && fault_case(ro, 0) && fault_case(rw, 2);
  return !munmap(ro, PAGE) && !munmap(rw, PAGE) && ok;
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
// Keep each frame live and smaller than a guard page so growth reaches the guard.
__attribute__((noinline)) static int consume_stack(unsigned depth) {
  volatile unsigned char frame[2048];
  frame[0] = (unsigned char)depth;
  if(depth == 0) { return frame[0]; }
  int result = consume_stack(depth - 1);
  return result + frame[0];
}

#define WORKER_BYTES (16 * 1024 * 1024)
#define WORKERS 2

static int heap_worker(unsigned seed, int ready, int release) {
  unsigned char* heap = malloc(WORKER_BYTES);
  if(!heap) { return 1; }
  for(size_t i = 0; i < WORKER_BYTES; i += PAGE) {
    heap[i] = (unsigned char)(seed + i / PAGE);
  }

  char token = 'R';
  if(write(ready, &token, 1) != 1) { return 1; }
  close(ready);
  if(read(release, &token, 1) != 0) { return 1; }
  for(size_t i = 0; i < WORKER_BYTES; i += PAGE) {
    if(heap[i] != (unsigned char)(seed + i / PAGE)) { return 1; }
  }
  // Leave the live allocation to process teardown.
  return 0;
}

struct heap_sample { long before, loaded, after; int ok; };

static int heap_batch(struct heap_sample* sample) {
  sample->after = -1;
  long before = free_pages();
  if(before < 0) { return 0; }
  int ready[2], release[2];
  if(pipe(ready) < 0) { return 0; }
  if(pipe(release) < 0) {
    close(ready[0]);
    close(ready[1]);
    return 0;
  }
  pid_t children[WORKERS];
  unsigned started = 0;
  for(; started < WORKERS; started++) {
    pid_t pid = fork();
    if(pid < 0) { break; }
    if(pid == 0) {
      close(ready[0]);
      close(release[1]);
      _exit(heap_worker(started + 1, ready[1], release[0]));
    }
    children[started] = pid;
  }
  close(ready[1]);
  close(release[0]);
  char token;
  unsigned resident = 0;
  while(resident < started && read(ready[0], &token, 1) == 1) { resident++; }
  long loaded = free_pages();
  close(ready[0]);
  close(release[1]); // EOF releases all workers after the physical-page sample.
  int ok = resident == WORKERS && loaded >= 0 &&
           before - loaded >= (long)WORKERS * WORKER_BYTES / PAGE;
  for(unsigned i = 0; i < started; i++) {
    if(!wait_code(children[i], 0)) { ok = 0; }
  }
  sample->before = before;
  sample->loaded = loaded;
  sample->after = free_pages();
  return ok;
}

static int process_memory_over_32_mib(void) {
  const size_t length = 40u * 1024u * 1024u;
  volatile unsigned char* data = mmap(NULL, length, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if(data == MAP_FAILED) { return 0; }
  for(size_t i = 0; i < length; i += PAGE) { data[i] = (unsigned char)(i / PAGE + 1); }
  int ok = 1;
  for(size_t i = 0; i < length; i += PAGE) {
    if(data[i] != (unsigned char)(i / PAGE + 1)) { ok = 0; break; }
  }
  return munmap((void*)data, length) == 0 && ok;
}

static int grow_heap_and_exit(void) {
  pid_t pid = fork();
  if(pid == 0) {
    unsigned char* first = sbrk(PAGE);
    if(first == (void*)-1) { _exit(1); }
    first[0] = 0x59;
    unsigned char* second = sbrk(PAGE);
    if(second != first + PAGE) { _exit(1); }
    second[0] = 0x60;
    _exit(first[0] == 0x59 && second[0] == 0x60 ? 0 : 1);
  }
  return wait_code(pid, 0);
}

static void lifecycle_case(void) {
  struct heap_sample warmup = {0}, batches[3] = {{0}};
  if(!heap_batch(&warmup)) {
    check(0, "resident-heap-warmup");
    return;
  }
  struct timespec start, finish;
  int timed = clock_gettime(CLOCK_MONOTONIC, &start) == 0;
  // Keep formatted output and its buffer allocations outside the measured interval.
  fflush(stdout);
  long baseline = free_pages();
  for(unsigned batch = 0; batch < 3; batch++) {
    batches[batch].ok = heap_batch(&batches[batch]);
  }
  timed = timed && clock_gettime(CLOCK_MONOTONIC, &finish) == 0;
  for(unsigned batch = 0; batch < 3; batch++) {
    struct heap_sample* sample = &batches[batch];
    printf("VM_PAGES before=%ld resident=%ld after=%ld\n", sample->before, sample->loaded, sample->after);
    check(sample->ok, "concurrent-resident-heaps");
    check(baseline > 0 && sample->after == baseline, "free-pages-after-waitpid");
  }
  check(timed, "lifecycle-clock");
  if(timed) {
    long ms = (finish.tv_sec - start.tv_sec) * 1000 +
              (finish.tv_nsec - start.tv_nsec) / 1000000;
    printf("VM_BENCH workers=%u mib-per-worker=16 elapsed-ms=%ld\n", 3 * WORKERS, ms);
  }

  if(!grow_heap_and_exit()) {
    check(0, "short-lived-child-warmup");
    return;
  }
  baseline = free_pages();
  for(unsigned cycle = 0; cycle < 24; cycle++) {
    if(!grow_heap_and_exit()) {
      check(0, "rapid-heap-growth-and-exit");
      return;
    }
  }
  long after = free_pages();
  printf("VM_PAGES rapid-before=%ld after=%ld\n", baseline, after);
  check(baseline > 0 && after == baseline, "rapid-heap-growth-and-exit");
}
int sync_phases_check(void);
int sync_condition_check(void);
int sync_robust_check(void);
int thread_debug_check(void);
int futex_check(void);
int user_cpu_check(int online);
int shared_remap_check(void);
int futex_lifetime_check(void);
int pthread_check(void);
int libc_threads_check(void);

static long long cpu_ns(clockid_t id) {
  struct timespec t;
  return clock_gettime(id, &t) ? -1 : (long long)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void* clock_worker(void* unused) {
  long long start = cpu_ns(CLOCK_THREAD_CPUTIME_ID);
  if(start < 0) { return NULL; }
  while(cpu_ns(CLOCK_THREAD_CPUTIME_ID) - start < 3000000) { __asm__ volatile("pause"); }
  return (void*)1;
}

static int extended_clocks(void) {
  struct timespec res;
  long long process = cpu_ns(CLOCK_PROCESS_CPUTIME_ID);
  pthread_t t;
  void* result;
  return process >= 0 && cpu_ns(CLOCK_MONOTONIC_RAW) >= 0 && cpu_ns(CLOCK_BOOTTIME) >= 0 &&
         clock_getres(CLOCK_THREAD_CPUTIME_ID,&res) == 0 && res.tv_nsec == 1000 &&
         clock_getres(CLOCK_MONOTONIC_RAW,&res) == 0 && res.tv_nsec > 0 && res.tv_nsec <= 1000 &&
         clock_getres(CLOCK_BOOTTIME,NULL) == 0 &&
         !pthread_create(&t,NULL,clock_worker,NULL) && !pthread_join(t,&result) && result &&
         cpu_ns(CLOCK_PROCESS_CPUTIME_ID) >= process + 3000000;
}

static int online_cpu_count(void) {
  FILE* cpus = fopen("/proc/cpus", "r");
  if(!cpus) { return -1; }
  char line[192];
  int count = 0;
  if(fgets(line, sizeof(line), cpus) && strstr(line, "callbacks dispatches steals")) {
    while(fgets(line, sizeof(line), cpus)) {
      if(strstr(line, " online ")) { ++count; }
    }
  }
  fclose(cpus);
  return count;
}

static int file_buffer_permissions(void) {
  char byte = 'A', result = 0;
  void* readonly = mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
  void* inaccessible = mmap(NULL, PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  int fd = open("/tmp/io-permissions", O_CREAT | O_RDWR | O_TRUNC, 0600);
  int ok = fd >= 0 && readonly != MAP_FAILED && inaccessible != MAP_FAILED &&
           write(fd, &byte, 1) == 1 && lseek(fd, 0, SEEK_SET) == 0 &&
           read(fd, readonly, 1) == -1 && errno == EFAULT &&
           write(fd, inaccessible, 1) == -1 && errno == EFAULT &&
           read(fd, &result, 1) == 1 && result == byte;
  if(fd >= 0) { close(fd); unlink("/tmp/io-permissions"); }
  if(readonly != MAP_FAILED) { munmap(readonly, PAGE); }
  if(inaccessible != MAP_FAILED) { munmap(inaccessible, PAGE); }
  return ok;
}

static int poll_buffer_permissions(void) {
  int ends[2];
  if(pipe(ends) < 0) { return 0; }
  char* pages = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  int ok = 0;
  if(pages != MAP_FAILED) {
    // One descriptor on each page. Only the write end is initially ready.
    struct pollfd* fds = (struct pollfd*)(pages + PAGE - sizeof(*fds));
    fds[0] = (struct pollfd){.fd = ends[0], .events = POLLIN};
    fds[1] = (struct pollfd){.fd = ends[1], .events = POLLOUT};
    ok = poll(fds, 2, 0) == 1 && fds[0].revents == 0 && fds[1].revents == POLLOUT &&
         mprotect(pages, 2 * PAGE, PROT_READ) == 0 &&
         poll(fds, 2, 0) == -1 && errno == EFAULT &&
         mprotect(pages, 2 * PAGE, PROT_READ | PROT_WRITE) == 0 &&
         write(ends[1], "p", 1) == 1 && poll(fds, 2, 0) == 2 &&
         fds[0].revents == POLLIN && fds[1].revents == POLLOUT &&
         poll(NULL, 0, 0) == 0;
    if(munmap(pages, 2 * PAGE) < 0) { ok = 0; }
  }
  close(ends[0]);
  close(ends[1]);
  return ok;
}

static int poll_timeout_writeback(void) {
  int ends[2];
  if(pipe(ends) < 0) { return 0; }
  struct pollfd fd = {.fd = ends[0], .events = POLLIN, .revents = -1};
  struct timespec start, finish;
  const int timeout_ms = 20;
  int ok = clock_gettime(CLOCK_MONOTONIC, &start) == 0 &&
           poll(&fd, 1, timeout_ms) == 0 && fd.revents == 0 &&
           clock_gettime(CLOCK_MONOTONIC, &finish) == 0;
  if(ok) {
    long long elapsed_ns = (finish.tv_sec - start.tv_sec) * 1000000000LL +
                           finish.tv_nsec - start.tv_nsec;
    ok = elapsed_ns >= timeout_ms * 1000000LL && write(ends[1], "p", 1) == 1 &&
         poll(&fd, 1, 0) == 1 && fd.revents == POLLIN;
  }
  close(ends[0]);
  close(ends[1]);
  return ok;
}

static int listdir_output(void) {
  const char* directory = "/dev";
  long length = __menios_syscall3(SYS_LISTDIR, (long)directory, 0, 0);
  if(length <= 2 || (size_t)length > SIZE_MAX - PAGE) { return 0; }
  size_t span = PAGE + (size_t)length;
  char* pages = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if(pages == MAP_FAILED) { return 0; }
  char* output = pages + PAGE - 2;
  output[length] = '?';
  int ok = __menios_syscall3(SYS_LISTDIR, (long)directory, (long)output, length - 1) == -ENOSPC &&
           __menios_syscall3(SYS_LISTDIR, (long)directory, (long)output, length) == length &&
           output[length - 1] == '\n' && output[length] == '?' &&
           __menios_syscall3(SYS_LISTDIR, (long)directory, (long)output, length + 1) == length &&
           output[length] == '\0' && (strncmp(output, "null\n", 5) == 0 || strstr(output, "\nnull\n"));
  return munmap(pages, span) == 0 && ok;
}

static int stat_buffer_permissions(void) {
  char* pages = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if(pages == MAP_FAILED) { return 0; }
  // Keep the structure aligned while placing its fields on both pages.
  struct stat* result = (struct stat*)(pages + PAGE - _Alignof(struct stat));
  struct stat expected;
  int ok = stat("/tmp", &expected) == 0 && S_ISDIR(expected.st_mode) &&
           stat("/tmp", result) == 0 && result->st_ino == expected.st_ino &&
           result->st_mode == expected.st_mode &&
           mprotect(pages, 2 * PAGE, PROT_READ) == 0 &&
           stat("/tmp", result) == -1 && errno == EFAULT &&
           mprotect(pages, 2 * PAGE, PROT_READ | PROT_WRITE) == 0 &&
           stat("/tmp", result) == 0 && result->st_ino == expected.st_ino;
  return munmap(pages, 2 * PAGE) == 0 && ok;
}

static int tmpfs_gap_check(void) {
  const char* path = "/tmp/vm-file-gap";
  int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);
  if(fd < 0) { return 0; }
  char expected[513] = {[0]='a', [512]='b'};
  char result[sizeof(expected)];
  int ok = write(fd, "a", 1) == 1 && lseek(fd, 512, SEEK_SET) == 512 &&
           write(fd, "b", 1) == 1 && lseek(fd, 0, SEEK_SET) == 0 &&
           read(fd, result, sizeof(result)) == (ssize_t)sizeof(result) &&
           memcmp(result, expected, sizeof(result)) == 0;
  close(fd);
  unlink(path);
  return ok;
}

static int framebuffer_mode_queries(void) {
  int fd = open("/dev/fb0", O_RDONLY);
  if(fd < 0) { return 0; }
  menios_fb_info_t geometry;
  menios_fb_modes_request_t query = {0};
  int ok = ioctl(fd, MENIOS_FB_IOCTL_GET_INFO, &geometry) == 0 &&
           ioctl(fd, MENIOS_FB_IOCTL_ENUM_MODES, &query) == 0 && query.written > 0;
  uint64_t total = query.written;
  menios_fb_mode_t mode;
  query = (menios_fb_modes_request_t){.modes=&mode, .capacity=1};
  ok = ok && ioctl(fd, MENIOS_FB_IOCTL_ENUM_MODES, &query) == 0 &&
       query.written == total && mode.width == geometry.width && mode.height == geometry.height &&
       mode.pitch == geometry.pitch && mode.bpp == geometry.bpp;
  close(fd);
  return ok;
}

static int framebuffer_map_cycle(void) {
  int fd = open("/dev/fb0", O_RDWR);
  if(fd < 0) { return 0; }
  if(ioctl(fd, MENIOS_FB_IOCTL_ACQUIRE, NULL) < 0) { close(fd); return 0; }
  void* pixels = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, 0);
  int released = ioctl(fd, MENIOS_FB_IOCTL_RELEASE, NULL);
  close(fd);
  if(pixels == MAP_FAILED) { return 0; }
  pid_t child = fork();
  if(child == 0) { _exit(0); }
  int ok = wait_code(child, 0);
  return munmap(pixels, PAGE) == 0 && released == 0 && ok;
}

int user_signal_mask_check(void);
int user_signal_fp_check(void);
int user_sigsuspend_mask_check(void);

static int child_check(int (*run)(void)) {
  pid_t child = fork();
  if(child == 0) { _exit(run() ? 0 : 1); }
  return wait_code(child, 0);
}

extern int signal_red_zone_probe(pid_t pid, int signo);
static volatile int delivered_signo;
static pid_t expected_signal_pid;

static void red_zone_handler(int signo) {
  delivered_signo = signo;
}

static void red_zone_info_handler(int signo, siginfo_t* info, void* context) {
  if(context && info && info->si_signo == signo && info->si_pid == expected_signal_pid) {
    delivered_signo = signo;
  }
}

static int signal_red_zone_check(void) {
  struct sigaction saved;
  struct sigaction action = {.sa_handler=red_zone_handler};
  expected_signal_pid = getpid();
  if(sigaction(SIGTERM, &action, &saved) < 0) { return 0; }
  delivered_signo = 0;
  int ok = signal_red_zone_probe(expected_signal_pid, SIGTERM) && delivered_signo == SIGTERM;
  action.sa_sigaction = red_zone_info_handler;
  action.sa_flags = SA_SIGINFO;
  delivered_signo = 0;
  ok = ok && sigaction(SIGTERM, &action, NULL) == 0 &&
       signal_red_zone_probe(expected_signal_pid, SIGTERM) && delivered_signo == SIGTERM;
  return sigaction(SIGTERM, &saved, NULL) == 0 && ok;
}

static int exec_page_boundaries(void) {
  pid_t child = fork();
  if(child == 0) {
    char* pages = mmap(NULL, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(pages == MAP_FAILED) { _exit(1); }
    char* path = pages + PAGE - 3;
    strcpy(path, "/bin/vm_check");
    char** args = (char**)(pages + 2 * PAGE - sizeof(char*));
    args[0] = path;
    args[1] = "--verify-exec-arguments";
    args[2] = "";
    args[3] = NULL;
    const char assignment[] = "VM_EXEC_TEST=page-end";
    char* value = pages + 3 * PAGE - sizeof(assignment);
    memcpy(value, assignment, sizeof(assignment));
    char* env[] = {value, NULL};
    execve(path, args, env);
    _exit(2);
  }
  return wait_code(child, 0);
}

static int mount_lifetime(void) {
  const char* path = "/home/vm-mount";
  if(mkdir(path, 0755) && errno != EEXIST) { return 0; }
  if(mount("tmpfs", path, "tmpfs", 0, NULL)) { return 0; }
  int fd = open("/home/vm-mount/item", O_CREAT | O_RDWR, 0600);
  int ok = fd >= 0 && umount(path) == -1 && errno == EBUSY;
  if(fd >= 0) { close(fd); }
  if(umount(path)) { return 0; }
  if(mount("tmpfs", path, "tmpfs", MS_RDONLY | MS_NOEXEC, NULL)) { return 0; }
  fd = open("/proc/mounts", O_RDONLY);
  char table[1024];
  ssize_t n = fd >= 0 ? read(fd, table, sizeof(table)-1) : -1;
  if(fd >= 0) { close(fd); }
  if(n > 0) { table[n] = 0; }
  ok = ok && n > 0 && strstr(table, "tmpfs /home/vm-mount tmpfs ro,noexec ") &&
       open("/home/vm-mount/item", O_CREAT | O_RDWR, 0600) == -1 && errno == EROFS;
  return umount(path) == 0 && rmdir(path) == 0 && ok;
}

static int symbolic_links(const char* dir) {
  char sym[96], cycle[96], path[96], target[64];
  snprintf(sym, sizeof(sym), "%s/vm-symbol", dir);
  snprintf(cycle, sizeof(cycle), "%s/vm-cycle", dir);
  snprintf(path, sizeof(path), "%s/vm-symbol/../bin/true", dir);
  struct stat st;
  int ok = symlink("/bin", sym) == 0 && lstat(sym, &st) == 0 && S_ISLNK(st.st_mode) &&
           readlink(sym, target, 2) == 2 && !memcmp(target, "/b", 2) &&
           stat(sym, &st) == 0 && S_ISDIR(st.st_mode) && stat(path, &st) == 0 && S_ISREG(st.st_mode);
  ok = ok && symlink("vm-cycle", cycle) == 0 && stat(cycle, &st) == -1 && errno == ELOOP;
  unlink(cycle);
  unlink(sym);
  return ok;
}

static int installed_programs(void) {
  DIR* dir = opendir("/bin");
  if(!dir) { return 0; }
  struct dirent* entry;
  int count = 0, ok = 1;
  while(ok && (entry = readdir(dir))) {
    if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) { continue; }
    char path[288], magic[4];
    snprintf(path, sizeof(path), "/bin/%s", entry->d_name);
    struct stat st;
    int fd = open(path, O_RDONLY);
    ok = fd >= 0 && stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
         (st.st_mode & 0777) == 0755 && !st.st_uid && !st.st_gid &&
         read(fd, magic, sizeof(magic)) == sizeof(magic) && !memcmp(magic, "\177ELF", 4);
    if(fd >= 0) { close(fd); }
    ++count;
  }
  closedir(dir);
  return ok && count > 0;
}

static int ext2_unlinked_fds(void) {
  const char* path = "/home/vm-volume/unlinked";
  int original = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
  if(original < 0) { return 0; }
  int independent = open(path, O_RDONLY);
  int duplicate = dup(original);
  struct stat before, st;
  int ok = independent >= 0 && duplicate >= 0 && fstat(original, &before) == 0 &&
           write(original, "a", 1) == 1 && unlink(path) == 0 &&
           stat(path, &st) == -1 && errno == ENOENT &&
           fstat(original, &st) == 0 && st.st_nlink == 0;
  int replacement = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
  ok = ok && replacement >= 0 && write(replacement, "new", 3) == 3 &&
       fstat(replacement, &st) == 0 && st.st_ino != before.st_ino;
  if(ok) {
    pid_t child = fork();
    if(child == 0) { _exit(write(duplicate, "b", 1) == 1 ? 0 : 1); }
    ok = wait_code(child, 0) && lseek(original, 0, SEEK_CUR) == 2;
  }
  close(original);
  char data[3];
  ok = ok && write(duplicate, "c", 1) == 1 && fsync(duplicate) == 0 && read(independent, data, 3) == 3 &&
       !memcmp(data, "abc", 3) && fstat(independent, &st) == 0 && st.st_nlink == 0 &&
       lseek(replacement, 0, SEEK_SET) == 0 && read(replacement, data, 3) == 3 &&
       !memcmp(data, "new", 3);
  if(independent >= 0) { close(independent); }
  if(duplicate >= 0) { close(duplicate); }
  if(replacement >= 0) { close(replacement); }
  return unlink(path) == 0 && ok;
}

static const char* synced_path = "/home/vm-volume/durable";

static const char* sparse_path = "/home/vm-volume/sparse";
static const off_t sparse_offset = 1024 * 1024 + 31;

static int ext2_sync_seed(void) {
  const char* at = "/home/vm-volume";
  if(mkdir(at, 0755) || mount("/dev/sata1p2", at, "ext2", 0, NULL)) { return 0; }
  const char* temporary = "/home/vm-volume/new";
  int previous = open(synced_path, O_CREAT | O_EXCL | O_RDWR, 0640);
  int fd = open(temporary, O_CREAT | O_EXCL | O_RDWR, 0640);
  int directory = open(at, O_RDONLY | O_DIRECTORY);
  struct stat st;
  if(previous < 0 || fd < 0 || directory < 0 || write(previous,"old",3) != 3 ||
     write(fd,"synced",6) != 6 || fsync(fd) || rename(temporary,synced_path) ||
     fstat(previous,&st) || st.st_nlink || ftruncate(previous,2) ||
     close(previous)) { return 0; }
  int hole = open(sparse_path,O_CREAT|O_EXCL|O_RDWR,0600);
  if(hole < 0 || truncate(sparse_path,sparse_offset+20) ||
     ftruncate(hole,-1) != -1 || errno != EINVAL ||
     lseek(hole,sparse_offset,SEEK_SET) != sparse_offset || write(hole,"x",1) != 1 ||
     ftruncate(hole,sparse_offset+3) || lseek(hole,0,SEEK_CUR) != sparse_offset+1 ||
     fsync(hole) || fsync(directory)) { return 0; }
  puts("STORAGE_SYNC_READY");
  fflush(stdout);
  for(;;) { pause(); }
}

static int ext2_remount(void) {
  const char* at = "/home/vm-volume";
  const char* file = "/home/vm-volume/file";
  const char* other = "/home/vm-volume/other";
  const char* sym = "/home/vm-volume/sym";
  const char* disk = "/dev/sata1p2";
  if(mkdir(at, 0755) || mount(disk, at, "ext2", 0, NULL)) { return 0; }
  int saved = open(synced_path, O_RDONLY);
  struct stat saved_stat;
  char bytes[6];
  if(saved < 0 || fstat(saved, &saved_stat) || saved_stat.st_size != sizeof(bytes) ||
     read(saved, bytes, sizeof(bytes)) != sizeof(bytes) || memcmp(bytes, "synced", sizeof(bytes)) ||
     close(saved) || unlink(synced_path)) { return 0; }
  int hole = open(sparse_path,O_RDONLY);
  if(hole < 0 || fstat(hole,&saved_stat) || saved_stat.st_size != sparse_offset+3 ||
     saved_stat.st_blocks != 6 || ftruncate(hole,0) != -1 || errno != EINVAL ||
     lseek(hole,sparse_offset-1,SEEK_SET) != sparse_offset-1 ||
     read(hole,bytes,4) != 4 || memcmp(bytes,"\0x\0\0",4) || close(hole) || unlink(sparse_path)) { return 0; }
  int pipefd[2];
  if(fsync(-1) != -1 || errno != EBADF || pipe(pipefd)) { return 0; }
  int pipe_result = fsync(pipefd[0]);
  int pipe_error = errno;
  close(pipefd[0]);
  close(pipefd[1]);
  if(pipe_result != -1 || pipe_error != EINVAL || !ext2_unlinked_fds()) { return 0; }
  static char data[4096];
  memset(data, 0x51, sizeof(data));
  int fd = open(file, O_CREAT | O_RDWR, 0600);
  int ok = fd >= 0;
  for(unsigned i = 0; i < 270 && ok; ++i) {
    data[0] = (char)i;
    ok = write(fd, data, sizeof(data)) == sizeof(data);
  }
  if(fd >= 0) { close(fd); }
  ok = ok && link(file, other) == 0 && chmod(other, 0640) == 0 && chown(file, 23, 47) == 0 &&
       symlink("other", sym) == 0 && unlink(file) == 0;
  if(umount(at)) { return 0; }
  for(int cycle = 0; cycle < 3; ++cycle) {
    if(mount(disk, at, "ext2", MS_RDONLY, NULL)) { return 0; }
    struct stat st;
    ok = ok && stat(sym, &st) == 0 && st.st_uid == 23 && st.st_gid == 47 &&
         st.st_nlink == 1 && (st.st_mode & 0777) == 0640 && st.st_size == 270 * sizeof(data);
    fd = open(sym, O_RDONLY);
    ok = ok && fd >= 0 && lseek(fd, 269 * sizeof(data), SEEK_SET) == 269 * sizeof(data) &&
         read(fd, data, sizeof(data)) == sizeof(data) && data[0] == (char)269 && data[4095] == 0x51;
    if(fd >= 0) { close(fd); }
    ok = ok && unlink(sym) == -1 && errno == EROFS;
    if(umount(at)) { return 0; }
  }
  return rmdir(at) == 0 && ok;
}

int user_fs_bench(unsigned files);
int user_random_check(const char* mode);
int uaccess_table_check(void);
int uaccess_random_check(uint64_t seed, unsigned iterations);
int uaccess_churn_check(void);
int uaccess_stress_main(int argc, char** argv);

#define SCALE_HINT ((void*)0x61001000ul)
static unsigned char* scale_pages[1024];

static void* exec_scale_worker(void* unused) {
  (void)unused;
  char* args[] = {"/bin/vm_check", "--scale-exec", NULL};
  execv(args[0], args);
  _exit(92);
}

static int region_scale(void) {
  const unsigned sizes[] = {128, 512, 1024};
  for(unsigned k = 0; k < sizeof(sizes)/sizeof(sizes[0]); ++k) {
    unsigned n = sizes[k];
    for(unsigned i = 0; i < n; ++i) {
      scale_pages[i] = mmap(i ? NULL : SCALE_HINT, PAGE, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANON, -1, 0);
      if(scale_pages[i] == MAP_FAILED) { return 0; }
      scale_pages[i][0] = i % 251;
      scale_pages[i][PAGE-1] = (i / 251) + 1;
    }
    pid_t child = fork();
    if(child == 0) {
      for(unsigned i=0; i<n; ++i) {
        if(scale_pages[i][0] != i % 251 || scale_pages[i][PAGE-1] != (i / 251) + 1) { _exit(1); }
        scale_pages[i][0] ^= 255;
      }
      if(n == 512) { exec_scale_worker(NULL); }
      if(n == 1024) {
        char bad_image[512] = {0};
        char* args[] = {"/tmp/invalid-scale-image", NULL};
        int fd = open(args[0], O_CREAT | O_WRONLY | O_TRUNC, 0700);
        if(fd < 0 || write(fd, bad_image, sizeof(bad_image)) != sizeof(bad_image) || close(fd)) { _exit(4); }
        if(execv(args[0], args) != -1 || unlink(args[0])) { _exit(5); }
        for(unsigned i = 0; i < n; ++i) {
          if(scale_pages[i][0] != (unsigned char)((i % 251) ^ 255)) { _exit(6); }
        }
        pthread_t thread;
        if(pthread_create(&thread, NULL, exec_scale_worker, NULL)) { _exit(2); }
        pthread_join(thread, NULL);
        _exit(3);
      }
      _exit(0);
    }
    if(!wait_code(child, 0)) { return 0; }
    for(unsigned j = 0; j < n; ++j) {
      unsigned i = (j * 701) % n;
      if(scale_pages[i][0] != i % 251 || scale_pages[i][PAGE-1] != (i / 251) + 1 ||
         munmap(scale_pages[i], PAGE)) { return 0; }
    }
    printf("VM_MAP touched=%u forked=%u retired=%u\n", n, n, n);
  }
  return 1;
}

int main(int argc, char** argv) {
  if(argc == 2 && !strcmp(argv[1], "--scale-exec")) {
    unsigned char* fresh = mmap(SCALE_HINT, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return fresh != SCALE_HINT || fresh[0] || munmap(fresh, PAGE);
  }
  if(argc == 3 && strcmp(argv[1], "--verify-exec-arguments") == 0) {
    const char* value = getenv("VM_EXEC_TEST");
    return !(strcmp(argv[0], "/bin/vm_check") == 0 && argv[2][0] == '\0' && argv[3] == NULL &&
             value && strcmp(value, "page-end") == 0);
  }
  if((argc == 3 || argc == 4) && !strcmp(argv[1], "fsbench")) {
    bool legacy = argc == 4 && !strcmp(argv[3],"fat");
    const char* config = legacy ? "/limine.conf" : "/boot/limine.conf";
    char mounts[2048];
    int fd = open("/proc/mounts",O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd,mounts,sizeof(mounts)-1);
    if(fd >= 0) { close(fd); }
    if(n > 0) { mounts[n] = 0; }
    int readable = open(config,O_RDONLY);
    char ch;
    int ok = readable >= 0 && read(readable,&ch,1) == 1;
    if(readable >= 0) { close(readable); }
    ok = ok && n > 0 && strstr(mounts,legacy ? "/ fat32 ro" : "/boot fat32 ro") &&
         open(config,O_WRONLY | O_TRUNC) < 0 && errno == EROFS &&
         chmod(config,0600) < 0 && errno == EROFS && unlink(config) < 0 && errno == EROFS;
    if(!legacy) {
      ok = ok && !umount("/boot") && !mkdir("/home/alternate",0755) &&
           !mount("/dev/sata0p2","/home/alternate","fat32",0,NULL) &&
           mkdir("/home/alternate/new",0755) < 0 && errno == EROFS;
    } else {
      ok = ok && !mount("/dev/sata1p1","/home","fat32",0,NULL);
    }
    if(!ok) { puts("FS_BENCH FAIL (boot protection)"); return 1; }
    return user_fs_bench(atoi(argv[2]));
  }
  if(argc == 2 && !strcmp(argv[1], "syncseed")) {
    ext2_sync_seed();
    puts("STORAGE_CHECK FAIL");
    return 1;
  }
  if(argc == 2 && !strcmp(argv[1], "storage")) {
    check(ext2_remount(), "ext2-mbr-remount");
    printf("STORAGE_CHECK %s\n", failures ? "FAIL" : "PASS");
    return !!failures;
  }
  if(argc >= 2 && !strcmp(argv[1], "uaccess-stress")) { return uaccess_stress_main(argc, argv); }
  if(argc == 2) { return user_random_check(argv[1]); }
  int online = online_cpu_count();
  printf("VM_CPUS online=%d\n", online);
  check(online > 0, "cpu-activity-snapshot");
  check(symbolic_links("/tmp"), "tmpfs-symbolic-links");
  struct stat alias;
  if(lstat("/bin/sh", &alias) == 0 && S_ISLNK(alias.st_mode)) {
    check(installed_programs(), "ext2-bin-programs");
    check(symbolic_links("/home"), "ext2-symbolic-links");
    check(stat("/boot/kernel.elf", &alias) == 0 && stat("/boot/limine.conf", &alias) == 0,
          "boot-files-on-esp");
  }
  check(mount_lifetime(), "mount-lifetime");
  check(tmpfs_gap_check(), "tmpfs-zero-filled-gap");
  check(file_buffer_permissions(), "file-buffer-permissions");
  check(poll_buffer_permissions(), "poll-buffer-permissions");
  check(stat_buffer_permissions(), "stat-buffer-permissions");
  check(poll_timeout_writeback(), "poll-timeout-writeback");
  check(listdir_output(), "listdir-output");
  check(uaccess_table_check(), "syscall-invalid-pointers");
  check(uaccess_random_check(0x507, 512), "syscall-pointer-random");
  check(uaccess_churn_check(), "syscall-mapping-churn");
  check(child_check(user_signal_mask_check), "signal-handler-mask");
  check(child_check(user_sigsuspend_mask_check), "sigsuspend-handler-mask");
  check(child_check(user_signal_fp_check), "signal-fp-state");
  check(signal_red_zone_check(), "signal-red-zone");
  check(process_memory_over_32_mib(), "process-memory-40-mib");
  check(exec_page_boundaries(), "exec-user-page-boundaries");
  struct winsize ws = {0};
  check(ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row && ws.ws_col, "tty-window-size");
  check(framebuffer_mode_queries(), "framebuffer-mode-queries");
  check(framebuffer_map_cycle(), "framebuffer-map-lifetime");
  check(user_cpu_check(online), "user-cpu-migration");
  check(image_mappings(), "elf-image-mappings");
  check(sibling_protection(), "sibling-page-revocation");
  check(private_protections(), "private-page-protections");
  check(region_scale(), "dynamic-region-scale");
  check(shared_remap_check(), "user-shared-remap");
  check(shared_surface_permissions(), "shared-surface-permissions");
  check(extended_clocks(), "extended-clocks");
  check(orphan_reaping(), "init-reaps-orphans");
  static const char readonly[] = "meniOS";
  uintptr_t stack_address = (uintptr_t)&stack_address;
  check((uintptr_t)main >= VM_TEXT_BASE && (uintptr_t)main < VM_RODATA_BASE &&
        (uintptr_t)readonly >= VM_RODATA_BASE && (uintptr_t)readonly < VM_DATA_BASE &&
        (uintptr_t)bss >= VM_DATA_BASE && (uintptr_t)bss < VM_IMAGE_LIMIT &&
        stack_address >= VM_STACK_TOP - VM_STACK_SIZE && stack_address < VM_STACK_TOP,
        "canonical-image-and-stack");
  check(fault_case((unsigned char*)(VM_RODATA_BASE - PAGE), 1), "image-guard-sigsegv");
  check(fault_case((unsigned char*)readonly, 0), "elf-rodata-write-sigsegv");
  check(stack_probe(), "sparse-stack-growth");
  pid_t overflow = fork();
  if(overflow == 0) {
    (void)consume_stack(1024);
    _exit(99);
  }
  int status;
  check(overflow > 0 && waitpid(overflow, &status, 0) == overflow &&
        WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "stack-overflow-sigsegv");
  // The x86-64 kernel text base from linker.ld is supervisor-only.
  check(fault_case((unsigned char*)UINT64_C(0xffffffff80000000), 1), "kernel-text-isolated");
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
  lifecycle_case();
done:
  check(thread_debug_check(), "pthread-debug-profile");
  check(sync_phases_check(), "pthread-sync-phases");
  check(sync_condition_check(), "pthread-sync-condition");
  check(sync_robust_check(), "pthread-robust-shared");
  check(futex_check(), "futex-wait-requeue");
  check(futex_lifetime_check(), "futex-cancel-fork-unmap");
  check(pthread_check(), "pthread-lifecycle");
  check(libc_threads_check(), "libc-threads");
  printf("VM_CHECK %s failures=%d\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
