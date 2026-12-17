/* Filesystem workload for a disposable QEMU image prepared by the host runner. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { BLOCKS = 64, BYTES = 4096 };
static unsigned char block[BYTES];
static const char* const seed = "/home/fsseed.bin";

struct sample {
  unsigned long hits, misses, evictions, writes, errors, pool, heap;
  long long ns;
};

static int snapshot(struct sample* sample) {
  char data[1024];
  const char* paths[] = {"/proc/blockcache", "/proc/heapinfo"};
  const char* keys[] = {"hits: ", "misses: ", "evictions: ", "writebacks: ",
                        "write_errors: ", "pool_bytes: ", "used_bytes: "};
  unsigned long* fields[] = {&sample->hits, &sample->misses, &sample->evictions,
                             &sample->writes, &sample->errors, &sample->pool, &sample->heap};
  for(int i = 0; i < 2; i++) {
    int fd = open(paths[i], O_RDONLY);
    if(fd < 0) { return 0; }
    ssize_t n = read(fd, data, sizeof(data) - 1);
    if(close(fd) || n <= 0) { return 0; }
    data[n] = 0;
    for(int j = i ? 6 : 0; j < (i ? 7 : 6); j++) {
      const char* key = strstr(data, keys[j]);
      if(!key) { return 0; }
      char* end;
      const char* value = key + strlen(keys[j]);
      *fields[j] = strtol(value, &end, 10);
      if(value == end || *end != '\n') { return 0; }
    }
  }
  struct timespec now;
  if(clock_gettime(CLOCK_MONOTONIC, &now)) { return 0; }
  sample->ns = (long long)now.tv_sec * 1000000000 + now.tv_nsec;
  return 1;
}

static int report(const char* name, struct sample* start, unsigned operations) {
  struct sample end;
  if(!snapshot(&end) || end.ns <= start->ns || end.errors != start->errors) { return 0; }
  printf("FS_METRIC %s ops=%u ns=%lld hits=%lu misses=%lu evictions=%lu writes=%lu "
         "heap_bytes=%lu heap_delta=%ld pool_bytes=%lu\n", name, operations,
         end.ns - start->ns, end.hits - start->hits, end.misses - start->misses,
         end.evictions - start->evictions, end.writes - start->writes, end.heap,
         (long)end.heap - (long)start->heap, end.pool);
  return 1;
}

static int read_seed(const char* name, int random_order) {
  struct sample start;
  if(!snapshot(&start)) { return 0; }
  int fd = open(seed, O_RDONLY);
  if(fd < 0) { return 0; }
  int ok = 1;
  for(unsigned i = 0; ok && i < BLOCKS; i++) {
    unsigned page = random_order ? (i * 37 + 11) % BLOCKS : i;
    if(random_order && lseek(fd, page * BYTES, SEEK_SET) != (off_t)(page * BYTES)) { ok = 0; break; }
    ok = read(fd, block, BYTES) == BYTES && block[0] == page && block[BYTES - 1] == page;
  }
  return close(fd) == 0 && ok && report(name, &start, BLOCKS);
}

static int write_file(void) {
  struct sample start;
  if(!snapshot(&start)) { return 0; }
  int fd = open("/home/fsbench/data.bin", O_CREAT | O_EXCL | O_WRONLY, 0600);
  if(fd < 0) { return 0; }
  int ok = 1;
  for(unsigned i = 0; ok && i < BLOCKS; i++) {
    memset(block, i, BYTES);
    ok = write(fd, block, BYTES) == BYTES;
  }
  return close(fd) == 0 && ok && report("seq_write", &start, BLOCKS);
}

static int directory_work(unsigned files, int lookup) {
  struct sample start;
  if(!snapshot(&start)) { return 0; }
  for(unsigned i = 0; i < files; i++) {
    char name[64];
    snprintf(name, sizeof(name), "/home/fsbench/f%u", i);
    if(lookup) {
      struct stat st;
      if(stat(name, &st) || !S_ISREG(st.st_mode) || st.st_size) { return 0; }
    } else {
      int fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0600);
      if(fd < 0 || close(fd)) { return 0; }
    }
  }
  return report(lookup ? "lookup" : "create", &start, files);
}

int user_fs_bench(unsigned files) {
  int ok = files > 0 && files <= 100000 && mkdir("/home/fsbench", 0700) == 0 &&
           read_seed("first_read", 0) && read_seed("repeat_read", 0) && read_seed("random_read", 1) &&
           write_file() && directory_work(files, 0) && directory_work(files, 1);
  printf("FS_BENCH %s\n", ok ? "PASS" : "FAIL");
  return !ok;
}
