#include <menios/net.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include <string.h>

static void delay(unsigned ms) {
  struct timespec t = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000};
  nanosleep(&t, NULL);
}
static int lookup(int fd, int raw, unsigned index, uint32_t target) {
  uint8_t frame[1514];
  for(unsigned i = 0; i < 500; i++) {
    // Compete for raw packets while the independent protocol queue is serviced.
    while(read(raw, frame, sizeof(frame)) > 0) {}
    net_neighbor_t n = {.interface = index, .address = target};
    if(ioctl(fd, NET_ARP_RESOLVE, &n) == 0) {
      const uint8_t expected[6] = {2, 0, 0, 0, 0, (uint8_t)(index + 1)};
      return memcmp(n.mac, expected, 6) ? -1 : 0;
    }
    if(errno != EAGAIN) { return errno; }
    delay(10);
  }
  return ETIMEDOUT;
}
#define CHECK(condition, message) do { if(!(condition)) { puts("STACK FAIL: " message); return 1; } } while(0)
int main(int argc, char** argv) {
  int fd = open("/dev/netctl", O_RDWR);
  CHECK(fd >= 0, "netctl open");
  CHECK(ioctl(fd, NET_CONFIG_SET, (void*)1) < 0 && errno == EFAULT, "invalid pointer");
  void* ro = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  CHECK(ro != MAP_FAILED, "readonly map");
  (void)*(volatile char*)ro;
  CHECK(ioctl(fd, NET_CONFIG_GET, ro) < 0 && errno == EFAULT, "readonly output");
  munmap(ro, 4096);
  int raw[2];
  for(unsigned index = 0; index < 2; index++) {
    net_config_t c = {.interface = index, .address = 0x0a00020f + (index << 8), .netmask = 0xffffff00};
    CHECK(ioctl(fd, NET_CONFIG_SET, &c) == 0, "configure");
    raw[index] = open(index ? "/dev/eth1" : "/dev/eth0", O_RDONLY);
    CHECK(raw[index] >= 0, "raw open");
    CHECK(lookup(fd, raw[index], index, 0x0a000202 + (index << 8)) == 0, "resolve");
    CHECK(lookup(fd, raw[index], index, 0x0a000202 + (index << 8)) == 0, "cached resolve");
    CHECK(lookup(fd, raw[index], index, 0x0a0002fa + (index << 8)) == EHOSTUNREACH, "no reply");
    CHECK(ioctl(fd, NET_CONFIG_SET, &c) == 0, "reconfigure");
    CHECK(lookup(fd, raw[index], index, 0x0a000202 + (index << 8)) == 0, "resolve after reset");
  }
  if(argc > 1 && !strcmp(argv[1], "age")) {
    puts("STACK aging neighbors");
    delay(61000);
    for(unsigned i = 0; i < 2; i++) {
      CHECK(lookup(fd, raw[i], i, 0x0a000202 + (i << 8)) == 0, "resolve after expiry");
    }
  }
  close(raw[0]); close(raw[1]); close(fd);
  puts("STACK PASS: ARP two interfaces, raw coexistence, retry and expiry");
  return 0;
}
