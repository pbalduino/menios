#include <menios/net.h>
#include "network_config.h"
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <netdb.h>
#include <arpa/inet.h>

int netctl_dhcp(int control, unsigned index, const char* action);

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
static int ping_address(const char* address) {
  net_ping_t ping = {.timeout_ms = 3000, .payload_size = 32};
  if(ipv4(address, &ping.destination)) {
    struct addrinfo hints = {.ai_family=AF_INET,.ai_socktype=SOCK_DGRAM}, *result;
    int error = getaddrinfo(address, NULL, &hints, &result);
    if(error) { printf("ping: %s\n", gai_strerror(error)); return 1; }
    ping.destination = ntohl(((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr); freeaddrinfo(result);
  }
  int fd = open("/dev/netctl", O_RDWR);
  if(fd < 0) { perror("netctl"); return 1; }
  if(ioctl(fd, NET_PING_START, &ping)) { perror("ping"); close(fd); return 1; }
  int rc;
  do {
    rc = ioctl(fd, NET_PING_GET, &ping);
    if(rc < 0 && errno == EAGAIN) {
      nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    } else { break; }
  } while(1);
  close(fd);
  if(rc < 0 || ping.result) {
    if(rc == 0) { errno = -ping.result; }
    perror("ping");
    return 1;
  }
  printf("reply from %s: time=%llu us\n", address, (unsigned long long)ping.elapsed_us);
  return 0;
}
static int resolve_name(const char* name, bool reverse) {
  if(reverse) {
    struct sockaddr_in address = {.sin_family=AF_INET}; char host[NI_MAXHOST];
    if(inet_pton(AF_INET, name, &address.sin_addr) != 1) { puts("invalid IPv4 address"); return 1; }
    int rc = getnameinfo((void*)&address, sizeof(address), host, sizeof(host), NULL, 0, NI_NAMEREQD);
    if(rc) { printf("resolve: %s\n", gai_strerror(rc)); return 1; }
    puts(host); return 0;
  }
  struct addrinfo hints = {.ai_family=AF_INET,.ai_socktype=SOCK_STREAM}, *result;
  int rc = getaddrinfo(name, NULL, &hints, &result);
  if(rc) { printf("resolve: %s\n", gai_strerror(rc)); return 1; }
  for(struct addrinfo* item = result; item; item = item->ai_next) {
    print_ip(ntohl(((struct sockaddr_in*)item->ai_addr)->sin_addr.s_addr)); puts("");
  }
  freeaddrinfo(result); return 0;
}
int main(int argc, char** argv) {
  if(argc == 3 && !strcmp(argv[1], "resolve")) { return resolve_name(argv[2], false); }
  if(argc == 3 && !strcmp(argv[1], "reverse")) { return resolve_name(argv[2], true); }
  if(argc>1 && !strcmp(argv[1],"network")) { return netctl_network(argc,argv); }
  if(argc == 3 && !strcmp(argv[1], "ping")) { return ping_address(argv[2]); }
  if(argc < 3 || strlen(argv[2]) != 1 || argv[2][0] < '0' || argv[2][0] > '3') {
    puts("usage: netctl show|arp|routes INDEX | config INDEX ADDRESS NETMASK | "
         "gateway INDEX ADDRESS | ping HOST | resolve NAME | reverse ADDRESS | dhcp INDEX [start|stop|status]");
    return 1;
  }
  unsigned index = argv[2][0] - '0';
  int fd = open("/dev/netctl", O_RDWR);
  if(fd < 0) { perror("netctl"); return 1; }
  net_config_t config = {.interface = index};
  int result = 0;
  if(!strcmp(argv[1], "dhcp") && (argc == 3 || argc == 4)) {
    result = netctl_dhcp(fd, index, argc == 4 ? argv[3] : "start");
  } else if(!strcmp(argv[1], "config") && argc == 5) {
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
  } else if(!strcmp(argv[1], "gateway") && argc == 4) {
    net_route_t route = {.index = index, .interface = index};
    if(ipv4(argv[3], &route.gateway)) { puts("invalid gateway"); result = 1; }
    else if(ioctl(fd, NET_ROUTE_SET, &route)) { perror("gateway"); result = 1; }
  } else if(!strcmp(argv[1], "routes") && argc == 3) {
    if(ioctl(fd, NET_CONFIG_GET, &config)) { perror("routes"); result = 1; }
    else if(config.address) {
      print_ip(config.address & config.netmask); printf(" mask="); print_ip(config.netmask);
      printf(" connected eth%u\n", index);
    }
    for(unsigned i = 0; i < NET_ROUTES; i++) {
      net_route_t route = {.index = i};
      if(ioctl(fd, NET_ROUTE_GET, &route)) {
        if(errno == ENOENT) { continue; }
        perror("routes"); result = 1; break;
      }
      if(route.interface != index) { continue; }
      print_ip(route.destination); printf(" mask="); print_ip(route.netmask);
      printf(" gateway="); print_ip(route.gateway);
      printf(" eth%u metric=%u\n", index, route.metric);
    }
  } else { puts("invalid arguments"); result = 1; }
  close(fd);
  return result;
}
