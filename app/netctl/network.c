#include "network_config.h"
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <time.h>

int network_load(const char* path, net_policy_t* policy) {
  int fd=open(path,O_RDONLY);
  if(fd<0) { printf("network: cannot open %s (errno=%d)\n",path,errno); fflush(stdout); return -1; }
  struct stat st;
  if(fstat(fd,&st) || !S_ISREG(st.st_mode)) {
    printf("network: %s must be a regular file\n",path); close(fd); fflush(stdout); return -1;
  }
  char data[NETWORK_FILE_MAX+1]; size_t size=0;
  while(size<sizeof(data)) {
    ssize_t count=read(fd,data+size,sizeof(data)-size);
    if(count<0) {
      if(errno==EINTR) { continue; }
      printf("network: cannot read %s (errno=%d)\n",path,errno); close(fd); fflush(stdout); return -1;
    }
    if(!count) { break; } size+=count;
  }
  close(fd); network_error_t error;
  if(network_parse(data,size,policy,&error)) {
    printf("%s:%u: ",path,error.line);
    if(error.interface>=0) { printf("eth%d: ",error.interface); }
    puts(error.message); fflush(stdout); return -1;
  }
  return 0;
}
static int absent_interfaces(int fd, const net_policy_t* policy) {
  for(unsigned i=0;i<NET_POLICY_INTERFACES;i++) {
    if(!policy->interfaces[i].method) { continue; }
    net_config_t config={.interface=i};
    if(ioctl(fd,NET_CONFIG_GET,&config)) {
      if(errno==ENODEV) { printf("network: eth%u is absent; section skipped\n",i); }
      else { perror("network interface"); return -1; }
    }
  }
  return 0;
}
static void print_ip(uint32_t ip) { printf("%u.%u.%u.%u",ip>>24,(ip>>16)&255,(ip>>8)&255,ip&255); }
int netctl_network(int argc, char** argv) {
  if(argc<3 || argc>4 || (strcmp(argv[2],"validate") && strcmp(argv[2],"apply") &&
     strcmp(argv[2],"reload") && strcmp(argv[2],"status") && strcmp(argv[2],"serve"))) {
    puts("usage: netctl network validate|apply|reload [FILE] | status"); return 1;
  }
  if(!strcmp(argv[2],"serve")) { return argc==3 ? network_serve() : 1; }
  int fd=open("/dev/netctl",O_RDWR);
  if(fd<0) { perror("network control"); return 1; }
  net_policy_request_t request={0}; int result=1;
  if(!strcmp(argv[2],"status")) {
    if(argc!=3) { goto done; }
    if(ioctl(fd,NET_POLICY_GET,&request)) { perror("network status"); goto done; }
    printf("network service=%s generation=%llu applied=%llu pending=%u result=%d\n",
      request.online ? "online" : "offline",(unsigned long long)request.generation,
      (unsigned long long)request.applied_generation,request.pending,request.result);
    for(unsigned i=0;i<NET_POLICY_INTERFACES;i++) {
      net_config_t config={.interface=i}; net_dns_t dns={.interface=i};
      if(ioctl(fd,NET_CONFIG_GET,&config)) { if(errno==ENODEV) { continue; } goto done; }
      if(ioctl(fd,NET_DNS_GET,&dns)) { goto done; }
      static const char* methods[]={"unmanaged","dhcp","static","disabled"};
      static const char* sources[]={"none","static","dhcp","override"};
      printf("eth%u method=%s address=",i,methods[request.applied.interfaces[i].method]); print_ip(config.address);
      printf(" dns_source=%s",sources[dns.source]);
      for(unsigned n=0;n<dns.count;n++) { printf(" dns%u=",n); print_ip(dns.addresses[n]); } puts("");
    }
    result=0; goto done;
  }
  const char* path=argc==4 ? argv[3] : "/etc/network.conf";
  if(network_load(path,&request.requested) || absent_interfaces(fd,&request.requested)) { goto done; }
  if(!strcmp(argv[2],"validate")) { puts("network: configuration valid"); result=0; goto done; }
  if(ioctl(fd,NET_POLICY_REQUEST,&request)) {
    printf("network: request rejected (errno=%d; check service, pending requests and interface ownership)\n",errno);
    goto done;
  }
  uint64_t generation=request.generation;
  for(unsigned n=0;n<50;n++) {
    if(ioctl(fd,NET_POLICY_GET,&request)) { perror("network result"); goto done; }
    if(request.generation!=generation) { puts("network: request superseded; inspect network status"); goto done; }
    if(!request.pending) {
      if(request.result) {
        if(request.result==-EPIPE) { puts("network: service exited during apply; check recovery with network status"); }
        else { printf("network: apply failed (errno=%d); previous configuration preserved\n",-request.result); }
        if(request.result==-EBUSY) { puts("Stop the manually started DHCP client before applying this policy."); }
        else if(request.result==-EADDRINUSE) { puts("UDP port 68 is already bound on a requested interface."); }
        else if(request.result==-ENOSPC) { puts("The route table has no free slot for this configuration."); }
      }
      else { puts("network: configuration applied; DHCP acquisition runs asynchronously"); result=0; }
      goto done;
    }
    nanosleep(&(struct timespec){.tv_nsec=100000000},NULL);
  }
  puts("network: request still pending; inspect network status before retrying");
done:
  close(fd); return result;
}
