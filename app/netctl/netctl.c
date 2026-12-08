#include <menios/net.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ipv4(const char* s, uint32_t* value) {
  uint32_t result = 0;
  for(unsigned i = 0; i < 4; i++) {
    if(*s < '0' || *s > '9') { return -1; }
    unsigned part = 0, digits = 0;
    while(*s >= '0' && *s <= '9') {
      if(++digits > 3) { return -1; }
      part = part * 10 + (unsigned)(*s++ - '0');
    }
    if(part > 255 || (i < 3 ? *s++ != '.' : *s != 0)) { return -1; }
    result = (result << 8) | part;
  }
  *value = result;
  return 0;
}
static void print_ip(uint32_t ip) {
  printf("%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
int main(int argc, char** argv) {
  if(argc < 3 || strlen(argv[2]) != 1 || argv[2][0] < '0' || argv[2][0] > '3') {
    puts("usage: netctl show|arp INDEX | netctl config INDEX ADDRESS NETMASK");
    return 1;
  }
  unsigned index = argv[2][0] - '0';
  int fd = open("/dev/netctl", O_RDWR);
  if(fd < 0) { perror("netctl"); return 1; }
  net_config_t config = {.interface = index};
  int result = 0;
  if(!strcmp(argv[1], "config") && argc == 5) {
    if(ipv4(argv[3], &config.address) || ipv4(argv[4], &config.netmask)) {
      puts("invalid IPv4 address or mask"); result = 1;
    } else if(ioctl(fd, NET_CONFIG_SET, &config)) { perror("config"); result = 1; }
  } else if(!strcmp(argv[1], "show") && argc == 3) {
    if(ioctl(fd, NET_CONFIG_GET, &config)) { perror("show"); result = 1; }
    else {
      printf("eth%u address=", index); print_ip(config.address);
      printf(" netmask="); print_ip(config.netmask); puts("");
    }
  } else if(!strcmp(argv[1], "arp") && argc == 3) {
    for(unsigned i = 0; i < NET_ARP_ENTRIES; i++) {
      net_neighbor_t n = {.interface = index, .index = i};
      if(ioctl(fd, NET_ARP_GET, &n)) { perror("arp"); result = 1; break; }
      if(!n.state) { continue; }
      print_ip(n.address);
      printf(" state=%u mac=%02x:%02x:%02x:%02x:%02x:%02x ttl_ms=%llu\n", n.state,
             n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5],
             (unsigned long long)n.remaining_ms);
    }
  } else { puts("invalid arguments"); result = 1; }
  close(fd);
  return result;
}
