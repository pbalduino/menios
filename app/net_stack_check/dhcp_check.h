#ifndef MENIOS_DHCP_CHECK_H
#define MENIOS_DHCP_CHECK_H
// Native DHCP integration checks; used by qemu_dhcp_validation.py.
static pid_t dhcp_spawn(int control, unsigned index) {
  pid_t child=fork();
  if(child==0) {
    close(control);
    char iface[2]={(char)('0'+index),0};
    char* args[]={"netctl","dhcp",iface,"start",NULL};
    execv("/bin/netctl",args); _exit(127);
  }
  return child;
}
static int dhcp_status(int fd, unsigned index, net_dhcp_t* lease) {
  *lease=(net_dhcp_t){.interface=index}; return ioctl(fd,NET_DHCP_GET,lease);
}
static int dhcp_wait_address(int fd, unsigned index, bool configured, unsigned seconds) {
  for(unsigned i=0;i<seconds*10;i++) {
    net_dhcp_t lease;
    if(dhcp_status(fd,index,&lease)) { return -1; }
    if((lease.address!=0)==configured) { return 0; }
    delay(100);
  }
  return -1;
}
static int dhcp_reap(pid_t pid, int expected) {
  int status;
  for(unsigned i=0;i<50;i++) {
    pid_t result=waitpid(pid,&status,WNOHANG);
    if(result==pid) { return WIFEXITED(status) && WEXITSTATUS(status)==expected ? 0 : -1; }
    if(result<0) { return -1; }
    delay(100);
  }
  return -1;
}
static void dhcp_progress(const char* message) { puts(message); fflush(stdout); }
static int dhcp_check(bool usernet) {
  int fd=open("/dev/netctl",O_RDWR);
  CHECK(fd>=0,"DHCP control open");
  CHECK(ioctl(fd,NET_DHCP_CLAIM,(void*)1)<0 && errno==EFAULT,"DHCP invalid claim pointer");
  void* ro=mmap(NULL,4096,PROT_READ,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
  CHECK(ro!=MAP_FAILED,"DHCP readonly map"); (void)*(volatile char*)ro;
  CHECK(ioctl(fd,NET_DHCP_CLAIM,ro)<0 && errno==EFAULT,"DHCP readonly claim output");
  munmap(ro,4096);
  net_dhcp_t initial={0};
  CHECK(ioctl(fd,NET_DHCP_GET,&initial)==0 && initial.state==NET_DHCP_OFF,"DHCP invalid claim no effects");
  int readonly=open("/dev/netctl",O_RDONLY); CHECK(readonly>=0,"DHCP readonly open");
  CHECK(ioctl(readonly,NET_DHCP_CLAIM,&initial)<0 && errno==EBADF,"DHCP readonly claim rejected");
  CHECK(ioctl(readonly,NET_DHCP_GET,&initial)==0,"DHCP readonly status"); close(readonly);
  unsigned count=usernet ? 1 : 2;
  pid_t children[2];
  for(unsigned i=0;i<count;i++) { children[i]=dhcp_spawn(fd,i); CHECK(children[i]>0,"DHCP spawn"); }
  for(unsigned i=0;i<count;i++) {
    CHECK(dhcp_wait_address(fd,i,true,20)==0,"DHCP acquisition");
    net_dhcp_t lease;
    CHECK(dhcp_status(fd,i,&lease)==0,"DHCP status");
    CHECK(lease.address==0x0a00020f+(i<<8) && lease.netmask==0xffffff00 &&
          lease.gateway==0x0a000202+(i<<8) && lease.dns_count==1 &&
          lease.dns[0]==(usernet ? 0x0a000203 : 0x08080808),"DHCP lease parameters");
    net_route_t route={.destination=0xc6336401};
    CHECK(ioctl(fd,NET_ROUTE_LOOKUP,&route)==0 && route.interface==0 && route.gateway==0x0a000202,
          "DHCP default route metric");
    net_config_t config={.interface=i};
    CHECK(ioctl(fd,NET_CONFIG_SET,&config)<0 && errno==EBUSY,"DHCP static conflict");
  }
  pid_t duplicate=dhcp_spawn(fd,0); CHECK(duplicate>0 && dhcp_reap(duplicate,1)==0,"DHCP duplicate client");
  if(usernet) {
    CHECK(check_ping(fd,0x0a000202,32,0)==0,"DHCP gateway ping");
  } else {
    dhcp_progress("DHCP PHASE renew"); delay(3500);
    dhcp_progress("DHCP PHASE rebind"); delay(7000);
    net_dhcp_t lease;
    CHECK(dhcp_status(fd,0,&lease)==0 && lease.address,"DHCP rebinding retained address");
    dhcp_progress("DHCP PHASE expire"); delay(9500);
    CHECK(dhcp_status(fd,0,&lease)==0 && !lease.address && !lease.dns_count,"DHCP expired configuration");
    CHECK(dhcp_status(fd,1,&lease)==0 && lease.address,"DHCP independent second lease");
    net_route_t route={.destination=0xc6336401};
    CHECK(ioctl(fd,NET_ROUTE_LOOKUP,&route)==0 && route.interface==1,"DHCP expired route removed");
    dhcp_progress("DHCP PHASE recover"); CHECK(dhcp_wait_address(fd,0,true,20)==0,"DHCP reacquisition");
    dhcp_progress("DHCP PHASE link");
    CHECK(dhcp_wait_address(fd,0,false,5)==0,"DHCP link loss cleanup");
    dhcp_progress("DHCP LINK DOWN"); CHECK(dhcp_wait_address(fd,0,true,10)==0,"DHCP link recovery");
  }
  for(unsigned i=0;i<count;i++) {
    net_dhcp_t stop={.interface=i};
    CHECK(ioctl(fd,NET_DHCP_STOP,&stop)==0,"DHCP stop");
    CHECK(dhcp_reap(children[i],0)==0,"DHCP clean exit");
    CHECK(dhcp_status(fd,i,&stop)==0 && stop.state==NET_DHCP_OFF && !stop.address && !stop.dns_count,
          "DHCP stop cleanup");
  }
  dhcp_progress("DHCP PHASE kill");
  children[0]=dhcp_spawn(fd,0); CHECK(children[0]>0,"DHCP restart");
  CHECK(dhcp_wait_address(fd,0,true,20)==0,"DHCP restart acquisition");
  CHECK(kill(children[0],SIGKILL)==0,"DHCP kill");
  int status; CHECK(waitpid(children[0],&status,0)==children[0],"DHCP kill reap");
  net_dhcp_t lease;
  CHECK(dhcp_status(fd,0,&lease)==0 && lease.state==NET_DHCP_OFF && !lease.address,"DHCP kill cleanup");
  close(fd); puts("STACK PASS: DHCP lifecycle"); return 0;
}

#endif
