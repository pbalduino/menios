#include "dhcp_client.h"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

typedef struct { int control, socket; unsigned interface; bool releasing; } client_io_t;
static volatile int interrupted;
static void interrupt(int signo) { (void)signo; interrupted=1; }
static uint64_t milliseconds(void) {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
  return (uint64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}
static void pause_poll(void) { nanosleep(&(struct timespec){.tv_nsec=100000000},NULL); }
static void address(uint32_t ip) { printf("%u.%u.%u.%u",ip>>24,(ip>>16)&255,(ip>>8)&255,ip&255); }
static int send_packet(void* context, uint32_t ip, const void* packet, size_t length) {
  client_io_t* io=context;
  struct sockaddr_in destination={.sin_family=AF_INET,.sin_port=htons(67),.sin_addr={.s_addr=htonl(ip)}};
  // A just-acquired/recovered lease may not have an ARP entry yet. Give
  // RELEASE a bounded chance to resolve it before closing and clearing routes.
  uint64_t deadline=milliseconds()+(io->releasing ? 500 : 0);
  for(;;) {
    if(sendto(io->socket,packet,length,0,(struct sockaddr*)&destination,sizeof(destination))>=0) { return 0; }
    if(!io->releasing || errno!=EAGAIN || milliseconds()>=deadline) { return -1; }
    nanosleep(&(struct timespec){.tv_nsec=20000000},NULL);
  }
}
static int apply_lease(void* context, net_dhcp_t* lease) {
  client_io_t* io=context;
  if(ioctl(io->control,NET_DHCP_APPLY,lease)) { perror("dhcp apply"); return -1; }
  printf("dhcp eth%u: address=",io->interface); address(lease->address);
  printf(" lease=%u seconds\n",lease->lease_seconds); fflush(stdout);
  return 0;
}
static void clear_lease(void* context) {
  client_io_t* io=context; net_dhcp_t lease={.interface=io->interface};
  ioctl(io->control,NET_DHCP_CLEAR,&lease);
}
static void report_state(void* context, unsigned state) {
  if(state==NET_DHCP_BOUND || state==NET_DHCP_OFF) { return; }
  client_io_t* io=context; net_dhcp_t lease={.interface=io->interface,.state=state};
  ioctl(io->control,NET_DHCP_STATE,&lease);
}
int netctl_dhcp(int control, unsigned index, const char* action) {
  net_dhcp_t status={.interface=index};
  if(!strcmp(action,"status")) {
    if(ioctl(control,NET_DHCP_GET,&status)) { perror("dhcp status"); return 1; }
    static const char* names[]={"off","selecting","requesting","bound","renewing","rebinding","waiting"};
    printf("eth%u dhcp=%s link=%s",index,status.state<=NET_DHCP_WAITING ? names[status.state] : "unknown",
           status.link_up ? "up" : "down");
    if(status.address) {
      printf(" address="); address(status.address); printf(" netmask="); address(status.netmask);
      printf(" gateway="); address(status.gateway); printf(" server="); address(status.server);
      printf(" remaining_ms=%llu\n",(unsigned long long)status.remaining_ms);
      for(unsigned i=0;i<status.dns_count;i++) { printf("dns%u=",i); address(status.dns[i]); puts(""); }
    } else { puts(""); }
    return 0;
  }
  if(!strcmp(action,"stop")) {
    if(ioctl(control,NET_DHCP_STOP,&status)) { perror("dhcp stop"); return 1; }
    uint64_t deadline=milliseconds()+3000;
    do {
      if(ioctl(control,NET_DHCP_GET,&status)) { perror("dhcp stop"); return 1; }
      if(status.state==NET_DHCP_OFF) { return 0; }
      pause_poll();
    } while(milliseconds()<deadline);
    puts("dhcp: stop requested; client has not exited yet"); return 1;
  }
  if(strcmp(action,"start")) { puts("usage: netctl dhcp INDEX [start|stop|status]"); return 1; }
  if(ioctl(control,NET_DHCP_CLAIM,&status)) {
    if(errno==EBUSY) { printf("dhcp eth%u: a client already owns this interface\n",index); }
    else if(errno==EADDRINUSE) {
      printf("dhcp eth%u: clear static configuration with netctl config %u 0.0.0.0 0.0.0.0 first\n",index,index);
    } else { perror("dhcp claim"); }
    return 1;
  }
  client_io_t io={.control=control,.interface=index,.socket=socket(AF_INET,SOCK_DGRAM,0)};
  if(io.socket<0) { perror("dhcp socket"); return 1; }
  int selected=index+1, enabled=1;
  struct sockaddr_in local={.sin_family=AF_INET,.sin_port=htons(68)};
  if(setsockopt(io.socket,SOL_SOCKET,SO_BINDTOIFINDEX,&selected,sizeof(selected)) ||
     setsockopt(io.socket,SOL_SOCKET,SO_BROADCAST,&enabled,sizeof(enabled)) ||
     fcntl(io.socket,F_SETFL,O_NONBLOCK) || bind(io.socket,(struct sockaddr*)&local,sizeof(local))) {
    perror("dhcp bind"); close(io.socket); return 1;
  }
  signal(SIGINT,interrupt); signal(SIGTERM,interrupt);
  dhcp_ops_t ops={.send=send_packet,.apply=apply_lease,.clear=clear_lease,.state=report_state};
  dhcp_client_t client;
  uint32_t seed=(uint32_t)milliseconds()^(uint32_t)getpid()^((uint32_t)status.mac[4]<<8)^status.mac[5];
  dhcp_init(&client,index,status.mac,seed,&ops,&io);
  printf("dhcp eth%u: started (keep this process running for renewal)\n",index); fflush(stdout);
  int result=0;
  while(!interrupted) {
    status=(net_dhcp_t){.interface=index};
    if(ioctl(control,NET_DHCP_GET,&status)) { perror("dhcp status"); result=1; break; }
    if(status.stop_requested) { break; }
    // The kernel may have expired a lease while this process was stopped.
    if(client.lease.address && !status.address) { client.link_seen=false; }
    dhcp_tick(&client,milliseconds(),status.link_up,status.link_changes);
    for(unsigned i=0;i<8;i++) {
      uint8_t packet[DHCP_PACKET_MAX];
      struct sockaddr_in source={0}; socklen_t source_size=sizeof(source);
      ssize_t count=recvfrom(io.socket,packet,sizeof(packet),MSG_TRUNC,(struct sockaddr*)&source,&source_size);
      if(count<0) {
        if(errno!=EAGAIN && errno!=EINTR && errno!=ENOBUFS && errno!=ECONNREFUSED && errno!=ENETUNREACH &&
           errno!=EHOSTUNREACH && errno!=ETIMEDOUT && errno!=EMSGSIZE && errno!=ENETDOWN) {
          perror("dhcp receive"); result=1; interrupted=1;
        }
        break;
      }
      if(source.sin_family==AF_INET && ntohs(source.sin_port)==67 && count<=(ssize_t)sizeof(packet)) {
        dhcp_input(&client,packet,count,milliseconds());
      }
    }
    pause_poll();
  }
  io.releasing=true;
  dhcp_stop(&client,milliseconds());
  close(io.socket);
  return result;
}
