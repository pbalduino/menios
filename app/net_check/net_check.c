#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/mman.h>

int main(int argc, char** argv) {
  int fd = open("/dev/eth0", O_RDWR);
  if(argc == 2 && strcmp(argv[1], "absent") == 0) {
    if(fd == -1 && errno == ENOENT) { puts("NETUSER ABSENT PASS"); return 0; }
    puts("NETUSER FAIL: unexpected device"); return 1;
  }
  if(fd < 0) { puts("NETUSER FAIL: open"); return 1; }
  void* readonly_buffer = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if(readonly_buffer == MAP_FAILED) { puts("NETUSER FAIL: readonly mapping"); return 1; }
  // Materialize the read-only page before checking the file-layer permissions.
  (void)*(volatile uint8_t*)readonly_buffer;
  uint8_t sent[1514], received[1514];
  struct stat st;
  if(fstat(fd, &st) || !S_ISCHR(st.st_mode) || lseek(fd,0,SEEK_SET)!=-1 || errno!=ESPIPE) {
    puts("NETUSER FAIL: metadata"); return 1;
  }
  if(write(fd, (void*)(uintptr_t)1, 60)!=-1 || errno!=EFAULT ||
     write(fd, (void*)(uintptr_t)0xffff800000000000ull,60)!=-1 || errno!=EFAULT ||
     write(fd, sent, 1515)!=-1 || errno!=EMSGSIZE) {
    puts("NETUSER FAIL: TX validation"); return 1;
  }
  const uint8_t peer[6] = {2,0,0,0,0,1};
  const uint8_t mac[6] = {0x52,0x54,0,0x12,0x34,0x56};
  for(unsigned sequence = 0; sequence < 192; sequence++) {
    size_t length = (size_t[]){60,512,1514}[sequence % 3];
    for(size_t i=0; i<length; i++) { sent[i] = (uint8_t)(sequence+i); }
    memcpy(sent,peer,6); memcpy(sent+6,mac,6);
    sent[12]=0x88; sent[13]=0xb5; sent[14]=(uint8_t)sequence;
    ssize_t result = -1;
    for(unsigned tries=0; tries<500; tries++) {
      result=write(fd,sent,length);
      if(result>=0 || (errno!=EAGAIN && errno!=ENETDOWN)) { break; }
      nanosleep(&(struct timespec){.tv_nsec=10000000}, NULL);
    }
    if(result!=(ssize_t)length) { puts("NETUSER FAIL: write"); return 1; }
    // Invalid memory and undersized buffers must not consume the pending frame.
    if(read(fd,(void*)(uintptr_t)1,1514)!=-1 || errno!=EFAULT) {
      puts("NETUSER FAIL: invalid buffer"); return 1;
    }
    if(read(fd,(void*)readonly_buffer,1514)!=-1 || errno!=EFAULT) {
      puts("NETUSER FAIL: readonly buffer"); return 1;
    }
    struct pollfd raw = {.fd=fd, .events=POLLIN};
    if(poll(&raw,1,5000) != 1 || !(raw.revents & POLLIN) ||
       read(fd,received,1) != -1 || errno != EMSGSIZE ||
       poll(&raw,1,0) != 1 || !(raw.revents & POLLIN)) {
      puts("NETUSER FAIL: raw frame readiness"); return 1;
    }
    result=read(fd,received,sizeof(received));
    if(result!=(ssize_t)length || memcmp(received,mac,6) || memcmp(received+6,peer,6) ||
       memcmp(received+12,sent+12,length-12)) {
      puts("NETUSER FAIL: payload"); return 1;
    }
  }
  close(fd);
  munmap(readonly_buffer, 4096);
  puts("NETUSER PASS: 192 userspace Ethernet round trips");
  return 0;
}
