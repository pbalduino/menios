#ifndef MENIOS_NETWORK_CHECK_H
#define MENIOS_NETWORK_CHECK_H
static int network_command(int control, const char* action, const char* path, int expected) {
  pid_t pid=fork();
  if(pid==0) {
    close(control);
    char* argv[]={"netctl","network",(char*)action,(char*)path,NULL};
    execv("/bin/netctl",argv); _exit(127);
  }
  if(pid<0) { return -1; }
  return dhcp_reap(pid,expected);
}
static int network_write(const char* path, const char* text) {
  int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
  if(fd<0) { return -1; }
  size_t size=strlen(text); ssize_t count=write(fd,text,size); int rc=close(fd);
  return count==(ssize_t)size && rc==0 ? 0 : -1;
}
static int network_ready(int fd, net_policy_request_t* request) {
  for(unsigned i=0;i<100;i++) {
    if(ioctl(fd,NET_POLICY_GET,request)) { return -1; }
    if(request->online && !request->pending) { return 0; }
    delay(100);
  }
  return -1;
}
static pid_t network_pid(void) {
  char processes[2048];
  long n=__menios_syscall2(SYS_PROC_LIST,(long)processes,sizeof(processes)-1);
  if(n<0 || n>=(long)sizeof(processes)) { return -1; }
  processes[n]=0;
  for(char* line=processes;line && *line;) {
    char* end=strchr(line,'\n'); if(end) { *end=0; }
    int pid; char state, name[64];
    if(sscanf(line,"%d %c %63s",&pid,&state,name)==3 && (!strcmp(name,"netctl") || !strcmp(name,"NETCTL"))) {
      return pid;
    }
    line=end ? end+1 : NULL;
  }
  return -1;
}
static int network_check(const char* mode) {
  int fd=open("/dev/netctl",O_RDWR); CHECK(fd>=0,"network control");
  net_policy_request_t request={0}; CHECK(network_ready(fd,&request)==0,"network service ready");
  if(!strcmp(mode,"network-idle") || !strcmp(mode,"network-none")) {
    delay(6000); net_config_t config={0}; int rc=ioctl(fd,NET_CONFIG_GET,&config);
    CHECK(!strcmp(mode,"network-none") ? rc<0 && errno==ENODEV : rc==0 && !config.address,"network idle address");
    CHECK(ioctl(fd,NET_POLICY_GET,&request)==0 && request.online,"network idle remains online");
    close(fd); puts("STACK PASS: network idle boot"); return 0;
  }
  if(!strcmp(mode,"network-persist")) {
    CHECK(request.applied_generation==1,"network applied once per boot");
    net_config_t config={0}; CHECK(ioctl(fd,NET_CONFIG_GET,&config)==0 && !config.address,"network persisted disabled");
    config.interface=1;
    CHECK(ioctl(fd,NET_CONFIG_GET,&config)==0 && config.address==0x0a00032a,"network persisted static");
    net_dns_t dns={.interface=1};
    CHECK(ioctl(fd,NET_DNS_GET,&dns)==0 && dns.count==1 && dns.addresses[0]==0x08080404,"network persisted DNS");
    CHECK(check_ping(fd,0x0a000302,32,0)==0,"network persisted gateway");
    close(fd); puts("STACK PASS: network persisted boot"); return 0;
  }
  if(!strcmp(mode,"network-static")) {
    net_config_t config={0};
    CHECK(ioctl(fd,NET_CONFIG_GET,&config)==0 && config.address==0x0a000228,"network static boot");
    net_dns_t dns={0}; CHECK(ioctl(fd,NET_DNS_GET,&dns)==0 && dns.addresses[0]==0x01010101,"network static DNS");
    CHECK(check_ping(fd,0x0a000202,32,0)==0,"network static gateway");
    close(fd); puts("STACK PASS: network static boot"); return 0;
  }
  CHECK(dhcp_wait_address(fd,0,true,15)==0,"network automatic DHCP");
  net_dhcp_t lease={0}; CHECK(ioctl(fd,NET_DHCP_GET,&lease)==0 && lease.address==0x0a00020f,"network boot lease");
  CHECK(check_ping(fd,0x0a000202,32,0)==0,"network boot gateway");
  CHECK(network_command(fd,"validate",NULL,0)==0,"network validate default");
  CHECK(network_command(fd,"validate","/dev/tty0",1)==0,"network rejects blocking device input");
  CHECK(network_write("/tmp/network-bad.conf","version=1\n[eth0]\nmethod=static\naddress=bad\n")==0,"network bad file");
  uint64_t generation=request.applied_generation;
  CHECK(network_command(fd,"reload","/tmp/network-bad.conf",1)==0,"network reject invalid reload");
  CHECK(ioctl(fd,NET_POLICY_GET,&request)==0 && request.applied_generation==generation,"network invalid unchanged");
  CHECK(ioctl(fd,NET_DHCP_GET,&lease)==0 && lease.address==0x0a00020f,"network invalid preserved lease");
  const char* mixed="version=1\n[eth0]\nmethod=static\naddress=10.0.2.40\nnetmask=255.255.255.0\n"
    "gateway=10.0.2.2\ndns=1.1.1.1\nmetric=200\n[eth1]\nmethod=dhcp\ndns=9.9.9.9\nmetric=20\n";
  CHECK(network_write("/tmp/network-mixed.conf",mixed)==0,"network mixed file");
  CHECK(network_command(fd,"apply","/tmp/network-mixed.conf",0)==0,"network mixed apply");
  CHECK(dhcp_wait_address(fd,1,true,15)==0,"network second DHCP");
  net_config_t config={0}; CHECK(ioctl(fd,NET_CONFIG_GET,&config)==0 && config.address==0x0a000228,"network static");
  net_dns_t dns={.interface=1};
  CHECK(ioctl(fd,NET_DNS_GET,&dns)==0 && dns.source==NET_DNS_OVERRIDE && dns.addresses[0]==0x09090909,
        "network DHCP DNS override");
  net_route_t route={.destination=0xc0000201};
  CHECK(ioctl(fd,NET_ROUTE_LOOKUP,&route)==0 && route.interface==1 && route.metric==20,"network route preference");
  CHECK(network_command(fd,"reload","/tmp/network-mixed.conf",0)==0,"network identical reload");
  CHECK(ioctl(fd,NET_POLICY_GET,&request)==0 && !request.changed,"network reload idempotent");
  pid_t service=network_pid(); CHECK(service>0,"network supervised process");
  generation=request.applied_generation;
  CHECK(kill(service,SIGKILL)==0,"network service kill");
  bool recovered=false;
  for(unsigned i=0;i<120;i++) {
    delay(100);
    CHECK(ioctl(fd,NET_POLICY_GET,&request)==0,"network recovery status");
    if(request.online && request.applied_generation>generation) { recovered=true; break; }
  }
  CHECK(recovered && network_pid()!=service,"network init recovery");
  CHECK(dhcp_wait_address(fd,1,true,15)==0,"network recovery DHCP");
  CHECK(ioctl(fd,NET_CONFIG_GET,&config)==0 && config.address==0x0a000228,"network recovery current policy");
  // This is intentionally different from the image template and survives reboot.
  const char* persisted="version=1\n[eth0]\nmethod=disabled\n[eth1]\nmethod=static\naddress=10.0.3.42\n"
    "netmask=255.255.255.0\ngateway=10.0.3.2\ndns=8.8.4.4\nmetric=25\n";
  CHECK(network_write("/etc/network.conf",persisted)==0,"network persist file");
  CHECK(network_command(fd,"reload",NULL,0)==0,"network reload persistent file");
  config=(net_config_t){0}; CHECK(ioctl(fd,NET_CONFIG_GET,&config)==0 && !config.address,"network disabled cleanup");
  dns=(net_dns_t){0}; CHECK(ioctl(fd,NET_DNS_GET,&dns)==0 && !dns.count,"network disabled DNS");
  close(fd); puts("STACK PASS: network reload and recovery"); return 0;
}
#endif
