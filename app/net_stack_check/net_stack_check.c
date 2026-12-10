#include <menios/net.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>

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
static int check_ping(int fd, uint32_t dest, unsigned payload, int expected) {
  net_ping_t ping = {.destination = dest, .timeout_ms = 500, .payload_size = payload};
  if(ioctl(fd, NET_PING_START, &ping)) { printf("ping start errno=%d\n", errno); return 1; }
  for(unsigned i = 0; i < 200; i++) {
    if(ioctl(fd, NET_PING_GET, &ping) == 0) {
      if(ping.result != expected) { printf("ping result=%d expected=%d\n", ping.result, expected); }
      return ping.result != expected;
    }
    if(errno != EAGAIN) { printf("ping get errno=%d\n", errno); return 1; }
    delay(10);
  }
  return 1;
}
static volatile int udp_alarm;
static void udp_alarm_handler(int signal_number) { (void)signal_number; udp_alarm = 1; }
static struct sockaddr_in udp_address(uint32_t ip, unsigned port) {
  return (struct sockaddr_in){.sin_family=AF_INET,.sin_port=htons(port),.sin_addr={htonl(ip)}};
}
static int udp_loopback(void) {
  int a=socket(AF_INET,SOCK_DGRAM,0), b=socket(AF_INET,SOCK_DGRAM,0);
  CHECK(a>=0 && b>=0,"UDP socket creation");
  struct sockaddr_in local=udp_address(0x7f000001,9901), peer=udp_address(0x7f000001,9902), source;
  CHECK(bind(a,(void*)&local,sizeof(local))==0 && bind(b,(void*)&peer,sizeof(peer))==0,"UDP bind");
  int collision=socket(AF_INET,SOCK_DGRAM,0);
  CHECK(bind(collision,(void*)&local,sizeof(local))==-1 && errno==EADDRINUSE,"UDP port conflict");
  close(collision);
  int duplicate=dup(a); CHECK(duplicate>=0,"UDP dup"); close(a); a=duplicate;
  CHECK(connect(a,(void*)&peer,sizeof(peer))==0,"UDP connect");
  char buffer[32]={0}; socklen_t length=sizeof(source);
  CHECK(getpeername(a,(void*)&source,&length)==0 && source.sin_port==peer.sin_port,"UDP peer name");
  struct iovec out[2]={{.iov_base="abc",.iov_len=3},{.iov_base="def",.iov_len=3}};
  struct msghdr message={.msg_iov=out,.msg_iovlen=2};
  CHECK(sendmsg(a,&message,0)==6,"UDP sendmsg");
  struct iovec in[2]={{.iov_base=buffer,.iov_len=2},{.iov_base=buffer+2,.iov_len=2}};
  message=(struct msghdr){.msg_iov=in,.msg_iovlen=2,.msg_name=&source,.msg_namelen=sizeof(source)};
  CHECK(recvmsg(b,&message,MSG_PEEK)==4 && message.msg_flags==MSG_TRUNC && !memcmp(buffer,"abcd",4),
        "UDP peek truncation");
  CHECK(recv(b,(void*)0xffff800000000000ull,32,0)==-1 && errno==EFAULT,"UDP invalid output");
  CHECK(recv(b,buffer,sizeof(buffer),0)==6 && !memcmp(buffer,"abcdef",6),"UDP intact after invalid output");
  CHECK(write(a,NULL,0)==0 && recv(b,NULL,0,0)==0,"UDP empty write");
  CHECK(write(a,"read",4)==4 && read(b,buffer,sizeof(buffer))==4,"UDP descriptor read/write");
  CHECK(fcntl(b,F_SETFL,O_NONBLOCK)==0,"UDP set nonblock");
  CHECK(recv(b,buffer,sizeof(buffer),0)==-1 && errno==EAGAIN,"UDP nonblock");
  CHECK(fcntl(b,F_SETFL,0)==0,"UDP clear nonblock");
  struct timeval timeout={.tv_usec=30000};
  CHECK(setsockopt(b,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))==0,"UDP timeout option");
  CHECK(recv(b,buffer,sizeof(buffer),0)==-1 && errno==EAGAIN,"UDP blocking timeout");
  timeout=(struct timeval){0}; setsockopt(b,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
  pid_t child=fork(); CHECK(child>=0,"UDP fork");
  if(!child) { delay(50); int rc=send(a,"wake",4,0); _exit(rc==4?0:1); }
  CHECK(recv(b,buffer,sizeof(buffer),0)==4 && !memcmp(buffer,"wake",4),"UDP blocking wake");
  int status; CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==0,"UDP child cleanup");
  CHECK(signal(SIGALRM,udp_alarm_handler)!=SIG_ERR,"UDP signal handler");
  alarm(1);
  CHECK(recv(b,buffer,sizeof(buffer),0)==-1 && errno==EINTR && udp_alarm,"UDP signal interruption");
  for(unsigned kill_mode=0;kill_mode<2;kill_mode++) {
    child=fork(); CHECK(child>=0,"UDP fork blocked child");
    if(!child) {
      int blocked=socket(AF_INET,SOCK_DGRAM,0);
      struct sockaddr_in bound=udp_address(0x7f000001,9910);
      if(blocked<0 || bind(blocked,(void*)&bound,sizeof(bound))) { _exit(2); }
      recv(blocked,buffer,sizeof(buffer),0); _exit(3);
    }
    delay(100);
    CHECK((kill_mode ? __menios_syscall2(SYS_PROC_KILL,child,7<<8) : kill(child,SIGKILL))==0,"UDP kill blocked child");
    CHECK(waitpid(child,&status,0)==child,"UDP killed child wait");
    CHECK(kill_mode ? (WIFEXITED(status) && WEXITSTATUS(status)==7) :
      (WIFSIGNALED(status) && WTERMSIG(status)==SIGKILL),"UDP killed child status");
    int reclaimed=socket(AF_INET,SOCK_DGRAM,0);
    struct sockaddr_in bound=udp_address(0x7f000001,9910);
    CHECK(reclaimed>=0 && bind(reclaimed,(void*)&bound,sizeof(bound))==0,"UDP killed child releases port");
    close(reclaimed);
  }
  struct sockaddr disconnect={.sa_family=AF_UNSPEC};
  CHECK(connect(a,&disconnect,sizeof(disconnect))==0,"UDP disconnect");
  CHECK(send(a,"x",1,0)==-1 && errno==EDESTADDRREQ,"UDP disconnected send");
  close(a); close(b);
  puts("UDP LOOPBACK PASS"); return 0;
}
static int udp_native(void) {
  CHECK(udp_loopback()==0,"UDP loopback suite");
  int control=open("/dev/netctl",O_RDWR); CHECK(control>=0,"UDP netctl");
  uint8_t data[1472], reply[1472]; memset(data,42,sizeof(data));
  for(unsigned i=0;i<2;i++) {
    int fd=socket(AF_INET,SOCK_DGRAM,0); CHECK(fd>=0,"UDP external socket");
    struct timeval timeout={.tv_sec=3};
    CHECK(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))==0,"UDP RX timeout");
    CHECK(setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout))==0,"UDP TX timeout");
    int one=1, index=i+1;
    CHECK(setsockopt(fd,SOL_SOCKET,SO_BROADCAST,&one,sizeof(one))==0,"UDP broadcast permission");
    CHECK(setsockopt(fd,SOL_SOCKET,SO_BINDTOIFINDEX,&index,sizeof(index))==0,"UDP interface selection");
    struct sockaddr_in peer=udp_address(0xffffffff,9001), local;
    CHECK(sendto(fd,data,17,0,(void*)&peer,sizeof(peer))==17,"UDP bootstrap send");
    CHECK(recv(fd,reply,sizeof(reply),0)==17 && !memcmp(data,reply,17),"UDP bootstrap receive");
    net_config_t c={.interface=i,.address=0x0a00020f+(i<<8),.netmask=0xffffff00};
    CHECK(ioctl(control,NET_CONFIG_SET,&c)==0,"UDP interface configuration");
    peer=udp_address(0x0a000202+(i<<8),9001);
    CHECK(connect(fd,(void*)&peer,sizeof(peer))==0,"UDP external connect");
    socklen_t size=sizeof(local);
    CHECK(getsockname(fd,(void*)&local,&size)==0 && ntohl(local.sin_addr.s_addr)==c.address &&
          ntohs(local.sin_port)>=49152,"UDP selected source and ephemeral port");
    CHECK(send(fd,NULL,0,0)==0 && recv(fd,NULL,0,0)==0,"UDP external empty datagram");
    CHECK(send(fd,data,sizeof(data),0)==sizeof(data),"UDP external MTU send");
    CHECK(recv(fd,reply,sizeof(reply),0)==sizeof(reply) && !memcmp(data,reply,sizeof(data)),"UDP external MTU echo");
    CHECK(send(fd,data,1473,0)==-1 && errno==EMSGSIZE,"UDP oversized send");
    close(fd);
  }
  close(control); puts("STACK PASS: UDP sockets"); return 0;
}

#include "dhcp_check.h"
#include "network_check.h"
#include "tcp_check.h"
#include "poll_check.h"
#include "dns_check.h"

int main(int argc, char** argv) {
  if(argc>1 && !strcmp(argv[1],"devices")) { return device_poll_native(); }
  if(argc>1 && !strcmp(argv[1],"poll")) { return poll_native(argc>2 ? (unsigned)atoi(argv[2]) : 0); }
  if(argc>1 && !strcmp(argv[1],"tcp-diagnostics")) { return tcp_diagnostics(); }
  if(argc>1 && !strcmp(argv[1],"dns")) { return dns_native(); }
  if(argc>1 && !strcmp(argv[1],"tcp")) { return tcp_native(argc>2 ? (unsigned)atoi(argv[2]) : 0); }
  if(argc>1 && !strncmp(argv[1],"network",7)) { return network_check(argv[1]); }
  if(argc>1 && !strcmp(argv[1],"dhcp")) { return dhcp_check(false); }
  if(argc>1 && !strcmp(argv[1],"dhcp-user")) { return dhcp_check(true); }
  if(argc > 1 && !strcmp(argv[1], "udp")) { return udp_native(); }
  if(argc > 1 && !strcmp(argv[1], "sockets")) {
    CHECK(udp_loopback()==0,"UDP loopback without NIC");
    int tcp = socket(AF_INET, SOCK_STREAM, 0); CHECK(tcp >= 0, "TCP socket"); close(tcp);
    CHECK(socket(99, SOCK_DGRAM, 0) == -1 && errno == EAFNOSUPPORT, "family validation");
    CHECK(bind(-1, NULL, 0) == -1 && errno == EBADF, "socket invalid descriptor");
    int regular = open("/dev/null", O_RDWR);
    CHECK(regular >= 0, "regular open");
    int type; socklen_t size = sizeof(type);
    CHECK(getsockopt(regular, SOL_SOCKET, SO_TYPE, &type, &size) == -1 && errno == ENOTSOCK, "not socket");
    CHECK(shutdown(regular, SHUT_RDWR) == -1 && errno == ENOTSOCK, "socket shutdown ABI");
    close(regular);
    struct in_addr address; char text[INET_ADDRSTRLEN];
    CHECK(inet_pton(AF_INET, "192.0.2.255", &address) == 1, "inet_pton");
    CHECK(ntohl(address.s_addr) == 0xc00002ff && ntohs(htons(1234)) == 1234, "byte order");
    CHECK(inet_ntop(AF_INET, &address, text, sizeof(text)) && !strcmp(text, "192.0.2.255"), "inet_ntop");
    CHECK(inet_pton(AF_INET, "256.1.2.3", &address) == 0, "invalid address");
    puts("STACK PASS: socket ABI and libc helpers");
    return 0;
  }
  int fd = open("/dev/netctl", O_RDWR);
  CHECK(fd >= 0, "netctl open");
  CHECK(ioctl(fd, NET_CONFIG_SET, (void*)1) < 0 && errno == EFAULT, "invalid pointer");
  void* ro = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  CHECK(ro != MAP_FAILED, "readonly map");
  (void)*(volatile char*)ro;
  CHECK(ioctl(fd, NET_CONFIG_GET, ro) < 0 && errno == EFAULT, "readonly output");
  munmap(ro, 4096);
  CHECK(check_ping(fd, 0x7f000001, 17, 0) == 0, "loopback");
  if(argc > 1 && !strcmp(argv[1], "loopback")) {
    close(fd); puts("STACK PASS: loopback without NIC"); return 0;
  }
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
  if(argc > 1 && !strcmp(argv[1], "ip")) {
    CHECK(check_ping(fd, 0x0a000202, 32, 0) == 0, "ICMP eth0");
    CHECK(check_ping(fd, 0x0a000302, 1472, 0) == 0, "ICMP eth1 MTU");
    net_route_t route = {.index = 0, .interface = 0, .gateway = 0x0a000202};
    CHECK(ioctl(fd, NET_ROUTE_SET, &route) == 0, "default route");
    route = (net_route_t){.index = 1, .interface = 1, .destination = 0xc0000200,
      .netmask = 0xffffff00, .gateway = 0x0a000302};
    CHECK(ioctl(fd, NET_ROUTE_SET, &route) == 0, "specific route");
    CHECK(check_ping(fd, 0xc0000263, 63, 0) == 0, "longest prefix");
    CHECK(check_ping(fd, 0xc6336401, 16, 0) == 0, "default gateway");
    CHECK(check_ping(fd, 0xc63364fa, 16, -ETIMEDOUT) == 0, "ICMP timeout");
    delay(100);
    puts("STACK IPv4 PASS");
  }
  close(raw[0]); close(raw[1]); close(fd);
  puts("STACK PASS: ARP two interfaces, raw coexistence, retry and expiry");
  return 0;
}
