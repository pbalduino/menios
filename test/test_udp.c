#define main socket_base_main
#define setUp socket_base_setup
#define tearDown socket_base_teardown
#include "test_socket.c"
#undef main
#undef setUp
#undef tearDown
#include "../src/kernel/drivers/net/netdev.c"
#include "../src/kernel/net/ethernet.c"
#include "../src/kernel/net/ipv4.c"
#include "../src/kernel/net/udp.c"
static unsigned wait_cycles, cycle_mode;
static void socket_wait_test_cycle(void);
#include "../src/kernel/net/socket_wait.c"
void enable_interrupts(void) {}
void disable_interrupts(void) {}
void proc_request_yield(void) {}
void proc_mark_ready(proc_info_p proc) { proc->state=PROC_STATE_READY; }
static void socket_wait_test_cycle(void) {
  wait_cycles++; now+=5000000;
  if(cycle_mode==1) {
    struct sockaddr_in source={.sin_family=AF_INET};
    socket_queue_push(socket_waiters->socket,"wake",4,&source);
  } else if(cycle_mode==2) { pending=true; }
  socket_wait_poll();
}

static netdev_t nics[2];
static uint8_t sent_frame[2][1514];
static unsigned sent_count[2];
static size_t sent_length[2];
int char_device_register(char_device_t* dev) { (void)dev; return 0; }
static int transmit_udp(netdev_t* dev, const void* data, size_t length) {
  unsigned n = dev == &nics[1];
  memcpy(sent_frame[n], data, length); sent_length[n] = length; sent_count[n]++; return 0;
}
static const netdev_ops_t nic_ops = {.transmit=transmit_udp};
static struct sockaddr_in addr(uint32_t ip, unsigned port) {
  struct sockaddr_in a = {.sin_family=AF_INET};
  net_write32((uint8_t*)&a.sin_addr.s_addr, ip); net_write16((uint8_t*)&a.sin_port, port); return a;
}
static socket_endpoint_t* udp_open(unsigned port) {
  int fd = call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0);
  TEST_ASSERT_TRUE(fd >= 0);
  socket_endpoint_t* socket = endpoint(fd);
  struct sockaddr_in a = addr(0,port);
  TEST_ASSERT_EQUAL_INT(0,socket_bind_endpoint(socket,&a));
  return socket;
}
void setUp(void) {
  policy_owner=NULL; memset(&policy_request,0,sizeof(policy_request)); memset(static_dns,0,sizeof(static_dns));
  memset(leases,0,sizeof(leases)); memset(route_owner,0,sizeof(route_owner));
  socket_base_setup(); wait_cycles=cycle_mode=0;
  memset(devices,0,sizeof(devices)); device_count=0;
  memset(configs,0,sizeof(configs)); memset(neighbors,0,sizeof(neighbors));
  memset(route_used,0,sizeof(route_used)); memset(handlers,0,sizeof(handlers));
  memset(error_handlers,0,sizeof(error_handlers)); memset(nics,0,sizeof(nics));
  memset(sent_count,0,sizeof(sent_count)); memset(udp_endpoints,0,sizeof(udp_endpoints));
  for(unsigned i=0;i<2;i++) {
    nics[i].ops=&nic_ops; nics[i].running=nics[i].link_up=true; nics[i].mac[0]=2; nics[i].mac[5]=i+1;
    TEST_ASSERT_EQUAL_INT(0,netdev_register(&nics[i]));
    net_config_t c={.interface=i,.address=0x0a00020f+(i<<8),.netmask=0xffffff00};
    TEST_ASSERT_EQUAL_INT(0,net_configure(&c));
    neighbors[i][0]=(arp_entry_t){.address=0x0a000202+(i<<8),.state=NET_NEIGHBOR_REACHABLE,
      .deadline=now+ARP_LIFETIME,.mac={2,0,0,0,0,9}};
  }
  net_ipv4_initialize(); net_udp_initialize();
  TEST_ASSERT_EQUAL_INT(0,socket_protocol_register(&udp_protocol));
}
void tearDown(void) { socket_base_teardown(); }
static void test_udp_loopback_binding_queues_and_zero(void) {
  socket_endpoint_t* a=udp_open(9000), *b=udp_open(9001);
  struct sockaddr_in dest=addr(0x7f000001,9001), source;
  char buffer[20];
  int fd=call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0);
  TEST_ASSERT_EQUAL_INT(-EADDRINUSE,socket_bind_endpoint(endpoint(fd),&dest));
  TEST_ASSERT_EQUAL_INT(3,udp_send(a,"abc",3,&dest));
  TEST_ASSERT_EQUAL_INT(3,udp_receive(b,buffer,sizeof(buffer),MSG_PEEK,&source));
  TEST_ASSERT_EQUAL_MEMORY("abc",buffer,3);
  TEST_ASSERT_EQUAL_INT(2,udp_receive(b,buffer,2,0,&source));
  TEST_ASSERT_EQUAL_INT(-EAGAIN,udp_receive(b,buffer,sizeof(buffer),0,&source));
  TEST_ASSERT_EQUAL_HEX32(0x7f000001,host_ip(source.sin_addr.s_addr));
  TEST_ASSERT_EQUAL_INT(0,udp_send(a,NULL,0,&dest));
  TEST_ASSERT_EQUAL_INT(0,udp_receive(b,NULL,0,0,&source));
  for(unsigned i=0;i<SOCKET_QUEUE_DEPTH;i++) { TEST_ASSERT_EQUAL_INT(1,udp_send(a,"q",1,&dest)); }
  TEST_ASSERT_EQUAL_INT(1,udp_send(a,"x",1,&dest));
  TEST_ASSERT_EQUAL_INT(-ENOBUFS,udp_receive(b,buffer,sizeof(buffer),0,&source));
  TEST_ASSERT_EQUAL_UINT(SOCKET_QUEUE_DEPTH,b->queue_count);
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE,udp_send(a,buffer,1473,&dest));
}
static void test_udp_checksum_lengths_and_two_interfaces(void) {
  socket_endpoint_t* a=udp_open(9000);
  uint8_t frame[1514], data[1472]; memset(data,42,sizeof(data));
  struct sockaddr_in source;
  for(unsigned i=0;i<2;i++) {
    struct sockaddr_in dest=addr(0x0a000202+(i<<8),9001);
    TEST_ASSERT_EQUAL_INT(1472,udp_send(a,data,sizeof(data),&dest));
    TEST_ASSERT_EQUAL_UINT(1514,sent_length[i]);
    uint8_t* packet=sent_frame[i]+34;
    TEST_ASSERT_EQUAL_UINT(0,udp_checksum(0x0a00020f+(i<<8),0x0a000202+(i<<8),packet,1480));
    memcpy(frame,sent_frame[i],1514);
    memcpy(frame,nics[i].mac,6); frame[11]=9;
    net_write32(frame+26,0x0a000202+(i<<8)); net_write32(frame+30,0x0a00020f+(i<<8));
    net_write16(frame+34,9001); net_write16(frame+36,9000);
    frame[24]=frame[25]=0; net_write16(frame+24,net_checksum(frame+14,20));
    frame[40]=frame[41]=0;
    // Explicit IPv4 zero checksum accepted, Ethernet padding excluded by IP length.
    netdev_rx_enqueue_locked(&nics[i],frame,1514); net_stack_poll();
    TEST_ASSERT_EQUAL_INT(1472,udp_receive(a,data,sizeof(data),0,&source));
    frame[41]=1; netdev_rx_enqueue_locked(&nics[i],frame,1514); net_stack_poll();
    TEST_ASSERT_EQUAL_INT(-EAGAIN,udp_receive(a,data,sizeof(data),0,&source));
    frame[41]=0; frame[39]--; netdev_rx_enqueue_locked(&nics[i],frame,1514); net_stack_poll();
    TEST_ASSERT_EQUAL_INT(-EAGAIN,udp_receive(a,data,sizeof(data),0,&source));
  }
}
static void test_udp_broadcast_bootstrap_and_peer_filter(void) {
  socket_endpoint_t* a=udp_open(68);
  struct sockaddr_in dest=addr(0xffffffff,67), source;
  char buffer[16];
  TEST_ASSERT_EQUAL_INT(-EACCES,udp_send(a,"boot",4,&dest));
  TEST_ASSERT_EQUAL_INT(0,udp_interface(a,1,true));
  net_config_t c={.interface=1}; TEST_ASSERT_EQUAL_INT(0,net_configure(&c));
  TEST_ASSERT_TRUE(nics[1].protocol_enabled);
  TEST_ASSERT_EQUAL_INT(4,udp_send(a,"boot",4,&dest));
  TEST_ASSERT_EQUAL_HEX32(0,net_read32(sent_frame[1]+26));
  TEST_ASSERT_EQUAL_MEMORY("\xff\xff\xff\xff\xff\xff",sent_frame[1],6);
  uint8_t packet[12]={0}; net_write16(packet,67); net_write16(packet+2,68); net_write16(packet+4,12);
  memcpy(packet+8,"boot",4);
  udp_input(0,0x0a000202,0xffffffff,packet,12);
  TEST_ASSERT_EQUAL_INT(-EAGAIN,udp_receive(a,buffer,sizeof(buffer),0,&source));
  uint8_t frame[60]={0}; memcpy(frame,nics[1].mac,6); frame[6]=2; frame[11]=9;
  net_write16(frame+12,NET_ETH_IPV4); frame[14]=0x45; frame[22]=64; frame[23]=17;
  net_write16(frame+16,32); net_write32(frame+26,0x0a000302); net_write32(frame+30,0xffffffff);
  net_write16(frame+24,net_checksum(frame+14,20)); memcpy(frame+34,packet,12);
  netdev_rx_enqueue_locked(&nics[1],frame,sizeof(frame)); net_stack_poll();
  TEST_ASSERT_EQUAL_INT(4,udp_receive(a,buffer,sizeof(buffer),0,&source));
  dest=addr(0x0a000202,67); TEST_ASSERT_EQUAL_INT(0,udp_interface(a,NET_LOOPBACK,false));
  TEST_ASSERT_EQUAL_INT(0,udp_connect(a,&dest));
  udp_input(0,0x0a000203,0x0a00020f,packet,12);
  TEST_ASSERT_EQUAL_INT(-EAGAIN,udp_receive(a,buffer,sizeof(buffer),0,&source));
  udp_input(0,0x0a000202,0x0a00020f,packet,12);
  TEST_ASSERT_EQUAL_INT(4,udp_receive(a,buffer,sizeof(buffer),0,&source));
}
static void test_udp_icmp_requires_recent_exact_quote_and_consumes_once(void) {
  socket_endpoint_t* a=udp_open(9000); struct sockaddr_in dest=addr(0x0a000202,9);
  TEST_ASSERT_EQUAL_INT(1,udp_send(a,"a",1,&dest));
  uint8_t quote[8]; memcpy(quote,sent_frame[0]+34,8);
  quote[7]^=1; udp_error(0x0a00020f,0x0a000202,quote,8,ECONNREFUSED);
  TEST_ASSERT_EQUAL_INT(0,a->error);
  quote[7]^=1; udp_error(0x0a00020f,0x0a000202,quote,8,ECONNREFUSED);
  TEST_ASSERT_EQUAL_INT(ECONNREFUSED,a->error);
  TEST_ASSERT_EQUAL_INT(-ECONNREFUSED,udp_send(a,"a",1,&dest));
  udp_error(0x0a00020f,0x0a000202,quote,8,ECONNREFUSED);
  TEST_ASSERT_EQUAL_INT(0,a->error);
}
static void test_udp_closed_port_icmp_and_ephemeral_cleanup(void) {
  int fd=call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0);
  socket_endpoint_t* socket=endpoint(fd);
  struct sockaddr_in dest=addr(0x7f000001,7777), local;
  memset(next_error,0,sizeof(next_error));
  TEST_ASSERT_EQUAL_INT(3,udp_send(socket,"odd",3,&dest));
  socket_get_local(socket,&local);
  TEST_ASSERT_TRUE(net_read16((uint8_t*)&local.sin_port)>=49152);
  TEST_ASSERT_EQUAL_INT(ECONNREFUSED,socket->error);
  TEST_ASSERT_EQUAL_INT(0,proc_file_close(current,fd));
  socket_endpoint_t* replacement=udp_open(net_read16((uint8_t*)&local.sin_port));
  TEST_ASSERT_EQUAL_INT(0,replacement->error);
}
static int udp_fd(void) { return call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0); }
static void test_udp_syscalls_iovecs_truncation_and_validation(void) {
  int a=udp_fd(), b=udp_fd(); struct sockaddr_in dest=addr(0x7f000001,5555);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_BIND,b,(uintptr_t)&dest,sizeof(dest),0,0,0));
  TEST_ASSERT_EQUAL_INT(0,call(SYS_CONNECT,a,(uintptr_t)&dest,sizeof(dest),0,0,0));
  struct sockaddr_in local; socklen_t length=sizeof(local);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_GETSOCKNAME,a,(uintptr_t)&local,(uintptr_t)&length,0,0,0));
  TEST_ASSERT_EQUAL_HEX32(0x7f000001,host_ip(local.sin_addr.s_addr));
  struct iovec out[2]={{"abc",3},{"def",3}};
  struct msghdr message={.msg_iov=out,.msg_iovlen=2};
  TEST_ASSERT_EQUAL_INT(6,call(SYS_SENDMSG,a,(uintptr_t)&message,0,0,0,0));
  char buffer[8]={0}; struct iovec in[2]={{buffer,2},{buffer+2,2}};
  message=(struct msghdr){.msg_iov=in,.msg_iovlen=2,.msg_name=&local,.msg_namelen=sizeof(local)};
  in[1].iov_base=(void*)0xffff800000000000ull;
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_RECVMSG,b,(uintptr_t)&message,0,0,0,0));
  TEST_ASSERT_EQUAL_UINT(1,endpoint(b)->queue_count);
  in[1].iov_base=buffer+2;
  TEST_ASSERT_EQUAL_INT(4,call(SYS_RECVMSG,b,(uintptr_t)&message,MSG_PEEK,0,0,0));
  TEST_ASSERT_EQUAL_INT(MSG_TRUNC,message.msg_flags); TEST_ASSERT_EQUAL_MEMORY("abcd",buffer,4);
  TEST_ASSERT_EQUAL_INT(6,call(SYS_RECVMSG,b,(uintptr_t)&message,MSG_TRUNC,0,0,0));
  TEST_ASSERT_EQUAL_UINT(0,endpoint(b)->queue_count);
  message.msg_iovlen=17;
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE,call(SYS_SENDMSG,a,(uintptr_t)&message,0,0,0,0));
  message.msg_iovlen=2; message.msg_controllen=1;
  TEST_ASSERT_EQUAL_INT(-EOPNOTSUPP,call(SYS_SENDMSG,a,(uintptr_t)&message,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(0,call(SYS_SENDTO,a,0,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(0,call(SYS_RECVFROM,b,0,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(4,file_write(current->files[a].file,"file",4));
  TEST_ASSERT_EQUAL_INT(4,file_read(current->files[b].file,buffer,sizeof(buffer)));
  TEST_ASSERT_EQUAL_MEMORY("file",buffer,4);
  struct sockaddr disconnect={.sa_family=AF_UNSPEC};
  TEST_ASSERT_EQUAL_INT(0,call(SYS_CONNECT,a,(uintptr_t)&disconnect,sizeof(disconnect),0,0,0));
  TEST_ASSERT_EQUAL_INT(-ENOTCONN,call(SYS_GETPEERNAME,a,(uintptr_t)&local,(uintptr_t)&length,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EDESTADDRREQ,call(SYS_SENDTO,a,(uintptr_t)buffer,1,0,0,0));
}
static void test_udp_options_and_actual_wait_deadline_signal_generation(void) {
  int fd=udp_fd(), value=1; socklen_t size=sizeof(value); socket_endpoint_t* socket=endpoint(fd);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_SETSOCKOPT,fd,SOL_SOCKET,SO_BROADCAST,(uintptr_t)&value,size,0));
  value=0;
  TEST_ASSERT_EQUAL_INT(0,call(SYS_GETSOCKOPT,fd,SOL_SOCKET,SO_BROADCAST,(uintptr_t)&value,(uintptr_t)&size,0));
  TEST_ASSERT_EQUAL_INT(1,value);
  value=3;
  TEST_ASSERT_EQUAL_INT(-ENODEV,call(SYS_SETSOCKOPT,fd,SOL_SOCKET,SO_BINDTOIFINDEX,(uintptr_t)&value,size,0));
  TEST_ASSERT_EQUAL_INT(-ENOPROTOOPT,call(SYS_SETSOCKOPT,fd,SOL_SOCKET,999,(uintptr_t)&value,size,0));
  struct timeval timeout={.tv_usec=10000};
  TEST_ASSERT_EQUAL_INT(0,call(SYS_SETSOCKOPT,fd,SOL_SOCKET,SO_RCVTIMEO,(uintptr_t)&timeout,sizeof(timeout),0));
  char byte;
  TEST_ASSERT_EQUAL_INT(-EAGAIN,call(SYS_RECVFROM,fd,(uintptr_t)&byte,1,0,0,0));
  TEST_ASSERT_EQUAL_UINT(2,wait_cycles); TEST_ASSERT_NULL(socket_waiters);
  pending=true;
  TEST_ASSERT_EQUAL_INT(-EINTR,call(SYS_RECVFROM,fd,(uintptr_t)&byte,1,0,0,0));
  pending=false;
  uint64_t generation=socket->generation; socket_notify(socket,SOCKET_EVENT_READ);
  TEST_ASSERT_EQUAL_INT(0,socket_wait(socket,SOCKET_EVENT_READ,generation,0));
  TEST_ASSERT_EQUAL_UINT(2,wait_cycles); TEST_ASSERT_NULL(socket_waiters);
  TEST_ASSERT_EQUAL_INT(0,socket_file_flags(socket->file,F_SETFL,O_NONBLOCK));
  TEST_ASSERT_EQUAL_INT(-EAGAIN,call(SYS_RECVFROM,fd,(uintptr_t)&byte,1,0,0,0));
  TEST_ASSERT_EQUAL_UINT(2,wait_cycles);
  socket_file_flags(socket->file,F_SETFL,0);
  cycle_mode=1;
  char buffer[4];
  TEST_ASSERT_EQUAL_INT(4,call(SYS_RECVFROM,fd,(uintptr_t)buffer,sizeof(buffer),0,0,0));
  TEST_ASSERT_EQUAL_MEMORY("wake",buffer,4); TEST_ASSERT_NULL(socket_waiters);
  cycle_mode=2;
  TEST_ASSERT_EQUAL_INT(-EINTR,call(SYS_RECVFROM,fd,(uintptr_t)buffer,sizeof(buffer),0,0,0));
  TEST_ASSERT_NULL(socket_waiters);
}

static void test_udp_per_interface_port_namespace(void) {
  socket_endpoint_t* a=endpoint(call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0));
  socket_endpoint_t* b=endpoint(call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0));
  struct sockaddr_in local=addr(0,68);
  TEST_ASSERT_EQUAL_INT(0,udp_interface(a,0,true));
  TEST_ASSERT_EQUAL_INT(0,udp_interface(b,1,true));
  TEST_ASSERT_EQUAL_INT(0,socket_bind_endpoint(a,&local));
  TEST_ASSERT_EQUAL_INT(0,socket_bind_endpoint(b,&local));
  int index=1;
  TEST_ASSERT_EQUAL_INT(-EADDRINUSE,udp_option(b,SO_BINDTOIFINDEX,true,&index));
  index=0; TEST_ASSERT_EQUAL_INT(-EADDRINUSE,udp_option(b,SO_BINDTOIFINDEX,true,&index));
  TEST_ASSERT_EQUAL_INT(0,udp_option(b,SO_BINDTOIFINDEX,false,&index)); TEST_ASSERT_EQUAL_INT(2,index);
  socket_endpoint_t* wildcard=endpoint(call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EADDRINUSE,socket_bind_endpoint(wildcard,&local));
  uint8_t packet[9]={0}; net_write16(packet,67); net_write16(packet+2,68); net_write16(packet+4,9);
  packet[8]=42; udp_input(1,0x0a000302,UINT32_MAX,packet,9);
  TEST_ASSERT_EQUAL_UINT(0,a->queue_count); TEST_ASSERT_EQUAL_UINT(1,b->queue_count);
}
static net_dhcp_t lease_for(unsigned index) {
  return (net_dhcp_t){.interface=index,.address=0x0a00020f+(index<<8),.netmask=0xffffff00,
    .gateway=0x0a000202+(index<<8),.server=0x0a000202+(index<<8),.dns={0x08080808},.dns_count=1,
    .lease_seconds=8,.renewal_seconds=4,.rebinding_seconds=7};
}
static void claim_lease(unsigned index, void* owner) {
  net_config_t empty={.interface=index}; TEST_ASSERT_EQUAL_INT(0,net_configure(&empty));
  net_dhcp_t data={.interface=index}; TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(owner,NET_DHCP_CLAIM,&data));
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_WAITING,data.state); TEST_ASSERT_TRUE(data.link_up);
}
static void test_dhcp_atomic_configuration_ownership_and_close(void) {
  int a,b; net_dhcp_t data={0};
  TEST_ASSERT_EQUAL_INT(-EADDRINUSE,net_dhcp_control(&a,NET_DHCP_CLAIM,&data));
  claim_lease(0,&a); claim_lease(1,&b);
  data=(net_dhcp_t){0}; TEST_ASSERT_EQUAL_INT(-EBUSY,net_dhcp_control(&b,NET_DHCP_CLAIM,&data));
  data=lease_for(0); TEST_ASSERT_EQUAL_INT(-EPERM,net_dhcp_control(&b,NET_DHCP_APPLY,&data));
  TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&a,NET_DHCP_APPLY,&data));
  TEST_ASSERT_EQUAL_HEX32(data.address,configs[0].address); TEST_ASSERT_TRUE(route_used[leases[0].route]);
  net_config_t manual={.interface=0}; TEST_ASSERT_EQUAL_INT(-EBUSY,net_configure(&manual));
  net_route_t route={.index=leases[0].route}; TEST_ASSERT_EQUAL_INT(-EBUSY,net_route_control(NET_ROUTE_DELETE,&route));
  route=(net_route_t){.index=10,.interface=0,.gateway=0x0a000202};
  TEST_ASSERT_EQUAL_INT(-EBUSY,net_route_control(NET_ROUTE_SET,&route));
  data=lease_for(1); TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&b,NET_DHCP_APPLY,&data));
  uint32_t source;
  TEST_ASSERT_EQUAL_INT(0,net_ipv4_select_locked(0xc0000201,0,1,false,&route,&source));
  TEST_ASSERT_EQUAL_UINT(1,route.interface); TEST_ASSERT_EQUAL_HEX32(0x0a00030f,source);
  net_dhcp_close(&a); TEST_ASSERT_EQUAL_UINT(0,configs[0].address); TEST_ASSERT_EQUAL_UINT(0,leases[0].data.dns_count);
  TEST_ASSERT_EQUAL_HEX32(0x0a00030f,configs[1].address); TEST_ASSERT_TRUE(leases[1].owner==&b);
  TEST_ASSERT_EQUAL_INT(0,net_configure(&manual));
  net_dhcp_close(&b); TEST_ASSERT_EQUAL_UINT(0,configs[1].address);
}
static void test_dhcp_watchdog_expiry_and_link_generation(void) {
  int owner; claim_lease(0,&owner); net_dhcp_t data=lease_for(0);
  TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  now+=8000000000ull; net_dhcp_poll();
  TEST_ASSERT_EQUAL_UINT(0,configs[0].address); TEST_ASSERT_FALSE(route_used[leases[0].route]);
  TEST_ASSERT_TRUE(leases[0].owner==&owner);
  data=lease_for(0); nics[0].stats.link_changes++;
  TEST_ASSERT_EQUAL_INT(-ENETDOWN,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  data.link_changes=1; TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  nics[0].stats.link_changes+=2; net_dhcp_poll(); // Down/up between polls still revokes the lease.
  TEST_ASSERT_EQUAL_UINT(0,configs[0].address);
  data=lease_for(0); data.link_changes=3;
  TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  nics[0].link_up=false; net_dhcp_poll(); TEST_ASSERT_EQUAL_UINT(0,configs[0].address);
  net_dhcp_close(&owner);
}
static void test_dhcp_invalid_apply_preserves_lease_and_stop(void) {
  int owner,other; claim_lease(0,&owner); net_dhcp_t data=lease_for(0);
  TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  uint64_t expiry=leases[0].expires;
  data=lease_for(0); data.gateway=0x0a000402;
  TEST_ASSERT_EQUAL_INT(-EINVAL,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  data=lease_for(0); data.dns_count=4;
  TEST_ASSERT_EQUAL_INT(-EINVAL,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  data=lease_for(0); data.rebinding_seconds=9;
  TEST_ASSERT_EQUAL_INT(-EINVAL,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  TEST_ASSERT_EQUAL_UINT64(expiry,leases[0].expires); TEST_ASSERT_EQUAL_HEX32(0x0a00020f,configs[0].address);
  data=(net_dhcp_t){0}; TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&other,NET_DHCP_STOP,&data));
  TEST_ASSERT_TRUE(data.stop_requested);
  data=lease_for(0); TEST_ASSERT_EQUAL_INT(-ENETDOWN,net_dhcp_control(&owner,NET_DHCP_APPLY,&data));
  TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&owner,NET_DHCP_CLEAR,&data));
  TEST_ASSERT_EQUAL_UINT(0,data.dns_count); TEST_ASSERT_EQUAL_UINT(0,data.address);
  net_dhcp_close(&owner);
}

static net_policy_t static_policy(void) {
  net_policy_t policy={.version=1};
  policy.interfaces[0]=(net_policy_interface_t){.method=NET_METHOD_STATIC,.address=0x0a00022a,
    .netmask=0xffffff00,.gateway=0x0a000202,.metric=90,.dns_count=1,.dns={0x01010101}};
  return policy;
}
static net_policy_request_t submit_policy(void* owner, net_policy_t policy, int preparation_error) {
  net_policy_request_t request={.requested=policy};
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(owner,NET_POLICY_REQUEST,&request));
  request.result=preparation_error;
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(owner,NET_POLICY_COMMIT,&request));
  return request;
}
static void test_network_policy_atomic_validation_and_preparation_failure(void) {
  int service,caller; net_policy_request_t request={0};
  TEST_ASSERT_EQUAL_INT(-ENXIO,net_policy_control(&caller,NET_POLICY_REQUEST,&request));
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(&service,NET_POLICY_CLAIM,&request));
  TEST_ASSERT_EQUAL_INT(-EBUSY,net_policy_control(&caller,NET_POLICY_CLAIM,&request));
  net_dhcp_t manual_claim={.interface=1};
  TEST_ASSERT_EQUAL_INT(-EPERM,net_dhcp_control(&service,NET_DHCP_CLAIM,&manual_claim));
  request=submit_policy(&service,static_policy(),0); TEST_ASSERT_EQUAL_INT(0,request.result);
  TEST_ASSERT_EQUAL_HEX32(0x0a00022a,configs[0].address); TEST_ASSERT_EQUAL_HEX32(0x0a00030f,configs[1].address);
  uint64_t generation=request.applied_generation;
  net_policy_t invalid=static_policy(); invalid.interfaces[1].method=NET_METHOD_STATIC;
  request.requested=invalid;
  TEST_ASSERT_EQUAL_INT(-EINVAL,net_policy_control(&caller,NET_POLICY_REQUEST,&request));
  TEST_ASSERT_EQUAL_HEX32(0x0a00022a,configs[0].address);
  net_policy_t changed=static_policy(); changed.interfaces[0].address=0x0a00022b;
  request=submit_policy(&service,changed,-ENOMEM);
  TEST_ASSERT_EQUAL_INT(-ENOMEM,request.result); TEST_ASSERT_EQUAL_UINT64(generation,request.applied_generation);
  TEST_ASSERT_EQUAL_HEX32(0x0a00022a,configs[0].address);
  request=(net_policy_request_t){.requested=changed};
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(&caller,NET_POLICY_REQUEST,&request));
  TEST_ASSERT_EQUAL_INT(-EBUSY,net_policy_control(&caller,NET_POLICY_REQUEST,&request));
  request.result=0;
  TEST_ASSERT_EQUAL_INT(-EPERM,net_policy_control(&caller,NET_POLICY_COMMIT,&request));
  request.generation++; TEST_ASSERT_EQUAL_INT(-EAGAIN,net_policy_control(&service,NET_POLICY_COMMIT,&request));
  net_policy_close(&service);
  TEST_ASSERT_EQUAL_UINT(0,configs[0].address); TEST_ASSERT_EQUAL_HEX32(0x0a00030f,configs[1].address);
  TEST_ASSERT_EQUAL_INT(-EPIPE,policy_request.result); TEST_ASSERT_FALSE(policy_request.online);
}
static void test_network_dhcp_static_dns_and_idempotent_reload(void) {
  int service; net_policy_request_t request={0};
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(&service,NET_POLICY_CLAIM,&request));
  net_policy_t policy=static_policy();
  policy.interfaces[1]=(net_policy_interface_t){.method=NET_METHOD_DHCP,.metric=20,.dns_count=1,.dns={0x09090909}};
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  TEST_ASSERT_EQUAL_UINT(3,request.changed); TEST_ASSERT_TRUE(leases[1].owner==&service);
  net_dhcp_t lease=lease_for(1); TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&service,NET_DHCP_APPLY,&lease));
  net_dns_t dns={.interface=0}; TEST_ASSERT_EQUAL_INT(0,net_dns_get(&dns));
  TEST_ASSERT_EQUAL_UINT(NET_DNS_STATIC,dns.source); TEST_ASSERT_EQUAL_HEX32(0x01010101,dns.addresses[0]);
  dns.interface=1; TEST_ASSERT_EQUAL_INT(0,net_dns_get(&dns));
  TEST_ASSERT_EQUAL_UINT(NET_DNS_OVERRIDE,dns.source); TEST_ASSERT_EQUAL_HEX32(0x09090909,dns.addresses[0]);
  net_route_t route={.destination=0xc0000201}; TEST_ASSERT_EQUAL_INT(0,net_route_control(NET_ROUTE_LOOKUP,&route));
  TEST_ASSERT_EQUAL_UINT(1,route.interface); TEST_ASSERT_EQUAL_UINT(20,route.metric);
  uint64_t expires=leases[1].expires;
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  TEST_ASSERT_EQUAL_UINT(0,request.changed);
  TEST_ASSERT_EQUAL_UINT64(expires,leases[1].expires);
  now+=8000000000ull; net_dhcp_poll();
  dns.interface=1; TEST_ASSERT_EQUAL_INT(0,net_dns_get(&dns)); TEST_ASSERT_EQUAL_UINT(0,dns.count);
  policy.interfaces[1].dns_count=0; policy.interfaces[1].dns[0]=0;
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  lease=lease_for(1); TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&service,NET_DHCP_APPLY,&lease));
  dns.interface=1; TEST_ASSERT_EQUAL_INT(0,net_dns_get(&dns));
  TEST_ASSERT_EQUAL_UINT(NET_DNS_DHCP,dns.source); TEST_ASSERT_EQUAL_HEX32(0x08080808,dns.addresses[0]);
  policy.interfaces[0]=(net_policy_interface_t){0}; // Removed previously managed section is disabled.
  policy.interfaces[1]=(net_policy_interface_t){.method=NET_METHOD_DISABLED};
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  TEST_ASSERT_EQUAL_UINT(0,configs[0].address); TEST_ASSERT_EQUAL_UINT(0,configs[1].address);
  TEST_ASSERT_NULL(leases[1].owner); dns.interface=0; TEST_ASSERT_EQUAL_INT(0,net_dns_get(&dns));
  TEST_ASSERT_EQUAL_UINT(0,dns.count); net_policy_close(&service);
}
static void test_network_conflicts_and_route_capacity_preserve_old_config(void) {
  int service,manual; net_policy_request_t request={0};
  claim_lease(1,&service);
  TEST_ASSERT_EQUAL_INT(-EBUSY,net_policy_control(&service,NET_POLICY_CLAIM,&request));
  net_dhcp_close(&service);
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(&service,NET_POLICY_CLAIM,&request));
  request=submit_policy(&service,static_policy(),0); TEST_ASSERT_EQUAL_INT(0,request.result);
  claim_lease(1,&manual);
  net_policy_t policy=static_policy(); policy.interfaces[0].address=0x0a000244;
  policy.interfaces[1]=(net_policy_interface_t){.method=NET_METHOD_DHCP,.metric=101};
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(-EBUSY,request.result);
  TEST_ASSERT_EQUAL_HEX32(0x0a00022a,configs[0].address); TEST_ASSERT_TRUE(leases[1].owner==&manual);
  net_dhcp_close(&manual);
  for(unsigned i=0;i<NET_ROUTES;i++) {
    if(!route_owner[i]) { route_used[i]=true; routes[i]=(net_route_t){.index=i,.interface=1}; }
  }
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(-ENOSPC,request.result);
  TEST_ASSERT_EQUAL_HEX32(0x0a00022a,configs[0].address); TEST_ASSERT_NULL(leases[1].owner);
  net_policy_close(&service);
}
static void test_network_service_recovery_and_manual_dhcp_stop(void) {
  int service,restarted; net_policy_request_t request={0};
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(&service,NET_POLICY_CLAIM,&request));
  net_policy_t policy={.version=1}; policy.interfaces[0]=(net_policy_interface_t){.method=NET_METHOD_DHCP,.metric=100};
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  net_dhcp_t lease=lease_for(0); TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&service,NET_DHCP_APPLY,&lease));
  TEST_ASSERT_EQUAL_INT(0,net_dhcp_control(&service,NET_DHCP_DROP,&lease));
  TEST_ASSERT_NULL(leases[0].owner); TEST_ASSERT_EQUAL_UINT(0,configs[0].address);
  request=submit_policy(&service,policy,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  TEST_ASSERT_EQUAL_UINT(1,request.changed); TEST_ASSERT_TRUE(leases[0].owner==&service);
  net_policy_close(&service);
  TEST_ASSERT_FALSE(policy_request.online); TEST_ASSERT_NULL(leases[0].owner);
  TEST_ASSERT_EQUAL_INT(0,net_policy_control(&restarted,NET_POLICY_CLAIM,&request));
  TEST_ASSERT_EQUAL_UINT(NET_METHOD_DHCP,request.applied.interfaces[0].method);
  request=submit_policy(&restarted,request.applied,0); TEST_ASSERT_EQUAL_INT(0,request.result);
  TEST_ASSERT_TRUE(leases[0].owner==&restarted); net_policy_close(&restarted);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_network_policy_atomic_validation_and_preparation_failure);
  RUN_TEST(test_network_dhcp_static_dns_and_idempotent_reload);
  RUN_TEST(test_network_conflicts_and_route_capacity_preserve_old_config);
  RUN_TEST(test_network_service_recovery_and_manual_dhcp_stop);

  RUN_TEST(test_udp_per_interface_port_namespace);
  RUN_TEST(test_dhcp_atomic_configuration_ownership_and_close);
  RUN_TEST(test_dhcp_watchdog_expiry_and_link_generation);
  RUN_TEST(test_dhcp_invalid_apply_preserves_lease_and_stop);

  RUN_TEST(test_udp_loopback_binding_queues_and_zero);
  RUN_TEST(test_udp_checksum_lengths_and_two_interfaces);
  RUN_TEST(test_udp_broadcast_bootstrap_and_peer_filter);
  RUN_TEST(test_udp_icmp_requires_recent_exact_quote_and_consumes_once);
  RUN_TEST(test_udp_closed_port_icmp_and_ephemeral_cleanup);
  RUN_TEST(test_udp_syscalls_iovecs_truncation_and_validation);
  RUN_TEST(test_udp_options_and_actual_wait_deadline_signal_generation);
  return UNITY_END();
}
