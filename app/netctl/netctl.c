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
#include <signal.h>

int netctl_tcp(int argc, char** argv);
int netctl_udp(int argc, char** argv);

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
#define PING_MAX_COUNT 1000u
#define PING_MAX_PAYLOAD 1472u

static volatile int ping_interrupted;

static void ping_interrupt(int signo) {
  (void)signo;
  ping_interrupted = 1;
}

static int ping_number(const char* text, unsigned minimum, unsigned maximum, unsigned* value) {
  unsigned result = 0;
  if(!*text) { return -1; }
  for(; *text; text++) {
    if(*text < '0' || *text > '9') { return -1; }
    unsigned digit = (unsigned)(*text - '0');
    if(result > (maximum - digit) / 10) { return -1; }
    result = result * 10 + digit;
  }
  if(result < minimum || result > maximum) { return -1; }
  *value = result;
  return 0;
}

static int ping_pause(long seconds, long nanoseconds) {
  struct timespec delay = {.tv_sec = seconds, .tv_nsec = nanoseconds};
  while(!ping_interrupted) {
    if(nanosleep(&delay, &delay) == 0) { return 0; }
    if(errno != EINTR) { return -1; }
  }
  return 0;
}

static int ping_address(int argc, char** argv) {
  const char* address = NULL;
  unsigned count = 1, size = 32;
  bool have_count = false, have_size = false;
  for(int i = 2; i < argc; i++) {
    if(!strcmp(argv[i], "-c") || !strcmp(argv[i], "-s")) {
      bool is_count = argv[i][1] == 'c';
      bool* seen = is_count ? &have_count : &have_size;
      if(*seen || ++i == argc || ping_number(argv[i], is_count ? 1 : 0,
          is_count ? PING_MAX_COUNT : PING_MAX_PAYLOAD, is_count ? &count : &size)) {
        goto usage;
      }
      *seen = true;
    } else if(argv[i][0] == '-' || !argv[i][0] || address) {
      goto usage;
    } else { address = argv[i]; }
  }
  if(!address) { goto usage; }

  uint32_t destination;
  if(ipv4(address, &destination)) {
    struct addrinfo hints = {.ai_family=AF_INET,.ai_socktype=SOCK_DGRAM}, *result;
    int error = getaddrinfo(address, NULL, &hints, &result);
    if(error) { printf("ping: %s\n", gai_strerror(error)); return 1; }
    destination = ntohl(((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(result);
  }
  int fd = open("/dev/netctl", O_RDWR);
  if(fd < 0) { perror("netctl"); return 1; }
  struct sigaction action = {.sa_handler = ping_interrupt}, previous;
  sigemptyset(&action.sa_mask);
  ping_interrupted = 0;
  if(sigaction(SIGINT, &action, &previous)) { perror("ping"); close(fd); return 1; }

  unsigned sent = 0, received = 0;
  uint64_t total = 0, minimum = 0, maximum = 0;
  bool failed = false;
  for(unsigned sequence = 1; sequence <= count && !ping_interrupted; sequence++) {
    net_ping_t ping = {.destination = destination, .timeout_ms = 3000, .payload_size = size};
    if(ioctl(fd, NET_PING_START, &ping)) { perror("ping"); failed = true; break; }
    sent++;
    int rc = -1;
    while(!ping_interrupted) {
      rc = ioctl(fd, NET_PING_GET, &ping);
      if(rc == 0) { break; }
      if(errno == EINTR) { continue; }
      if(errno != EAGAIN) { break; }
      if(ping_pause(0, 10000000)) { break; }
    }
    if(ping_interrupted) { break; }
    if(rc < 0) { perror("ping"); failed = true; break; }
    if(ping.result) {
      printf("ping: seq=%u: %s\n", sequence, strerror(-ping.result));
    } else {
      printf("reply from %s: time=%llu us seq=%u bytes=%u\n", address,
             (unsigned long long)ping.elapsed_us, sequence, size);
      if(!received || ping.elapsed_us < minimum) { minimum = ping.elapsed_us; }
      if(ping.elapsed_us > maximum) { maximum = ping.elapsed_us; }
      total += ping.elapsed_us;
      received++;
    }
    // Report each probe immediately, including when output is redirected.
    if(fflush(stdout) == EOF) { perror("ping"); failed = true; break; }
    // Keep requests sequential and pause between completed probes.
    if(sequence < count && ping_pause(1, 0)) { perror("ping"); failed = true; break; }
  }
  close(fd); // Also cancels any probe interrupted before completion.
  unsigned loss = sent ? (sent - received) * 1000u / sent : 0;
  printf("--- %s ping statistics ---\n", address);
  printf("%u packets transmitted, %u received, %u.%u%% packet loss\n",
         sent, received, loss / 10, loss % 10);
  if(received) {
    printf("rtt min/avg/max = %llu/%llu/%llu us\n", (unsigned long long)minimum,
           (unsigned long long)(total / received), (unsigned long long)maximum);
  }
  int status = ping_interrupted ? 130 : (failed || received != count ? 1 : 0);
  if(sigaction(SIGINT, &previous, NULL)) { perror("ping"); return 1; }
  return status;

usage:
  puts("usage: netctl ping HOST [-c COUNT] [-s BYTES] (count 1..1000, bytes 0..1472)");
  return 2;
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
  if(argc > 1 && !strcmp(argv[1], "tcp")) { return netctl_tcp(argc, argv); }
  if(argc > 1 && !strcmp(argv[1], "udp")) { return netctl_udp(argc, argv); }
  if(argc == 3 && !strcmp(argv[1], "resolve")) { return resolve_name(argv[2], false); }
  if(argc == 3 && !strcmp(argv[1], "reverse")) { return resolve_name(argv[2], true); }
  if(argc>1 && !strcmp(argv[1],"network")) { return netctl_network(argc,argv); }
  if(argc > 1 && !strcmp(argv[1], "ping")) { return ping_address(argc, argv); }
  if(argc < 3 || strlen(argv[2]) != 1 || argv[2][0] < '0' || argv[2][0] > '3') {
    puts("usage: netctl show|arp|routes INDEX | config INDEX ADDRESS NETMASK | "
         "gateway INDEX ADDRESS | ping HOST [-c COUNT] [-s BYTES] | resolve NAME | reverse ADDRESS | dhcp INDEX [start|stop|status] | "
         "udp client HOST PORT [MESSAGE ...] | udp server ADDRESS PORT [COUNT] | "
         "tcp client|connect|server ... | tcp show");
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
