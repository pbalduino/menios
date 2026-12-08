#include <unity.h>
#define calloc dns_test_calloc
#define socket dns_test_socket
#define connect dns_test_connect
#define bind dns_test_bind
#define close dns_test_close
#define open dns_test_open
#define ioctl dns_test_ioctl
#define setsockopt dns_test_setsockopt
#define getsockopt dns_test_getsockopt
#define getpeername dns_test_getpeername
#define send dns_test_send
#define recv dns_test_recv
#define recvfrom dns_test_recvfrom
#define clock_gettime dns_test_clock
#define nanosleep dns_test_sleep
#define getpid dns_test_pid
#include "../src/libc/dns_wire.c"
#include "../src/libc/netdb.c"
#include <stdarg.h>
#undef calloc
extern void* calloc(size_t count, size_t size);
static unsigned allocation_calls, allocation_fail;
void* dns_test_calloc(size_t count, size_t size) {
  if(++allocation_calls == allocation_fail) { return NULL; }
  return calloc(count, size);
}
static uint64_t fake_time;
static unsigned mode, queries, tcp_queries, sockets_live, read_attempt, auto_reads, selected_interface;
static uint32_t auto_server, auto_source, bound_source;
static uint8_t request[512], tcp_request[512], tcp_response[4098];
static size_t request_size, tcp_request_size, tcp_response_size, tcp_offset;
static struct sockaddr_in remote_address;
int dns_test_clock(clockid_t id, struct timespec* out) {
  (void)id; *out = (struct timespec){.tv_sec=fake_time/1000,.tv_nsec=(fake_time%1000)*1000000}; return 0;
}
int dns_test_sleep(const struct timespec* delay, struct timespec* remaining) {
  (void)remaining; fake_time += delay->tv_sec*1000 + delay->tv_nsec/1000000; return 0;
}
pid_t dns_test_pid(void) { return 123; }
int dns_test_open(const char* path, int flags, ...) { (void)path; (void)flags; sockets_live++; return 10; }
int dns_test_close(int fd) { (void)fd; TEST_ASSERT_TRUE(sockets_live > 0); sockets_live--; return 0; }
int dns_test_ioctl(int fd, unsigned long op, ...) {
  (void)fd; va_list args; va_start(args,op); void* value=va_arg(args,void*); va_end(args);
  if(op == NET_DNS_GET) {
    net_dns_t* dns=value; auto_reads++;
    dns->count = dns->interface == 0 && auto_server ? 1 : 0;
    dns->source = NET_DNS_STATIC; dns->addresses[0] = auto_server; return 0;
  }
  if(op == NET_CONFIG_GET) { net_config_t* c=value; c->address=auto_source; return 0; }
  return -1;
}
int dns_test_socket(int family, int type, int protocol) {
  (void)family; (void)protocol; sockets_live++;
  if(type & SOCK_STREAM) { tcp_request_size=tcp_response_size=tcp_offset=0; tcp_queries++; return 4; }
  read_attempt=0; return 3;
}
int dns_test_bind(int fd, const struct sockaddr* local, socklen_t size) {
  (void)fd; (void)size; bound_source=((const struct sockaddr_in*)local)->sin_addr.s_addr; return 0;
}
int dns_test_connect(int fd, const struct sockaddr* address, socklen_t size) {
  (void)fd; (void)size; remote_address=*(const struct sockaddr_in*)address; return 0;
}
int dns_test_setsockopt(int fd, int level, int option, const void* value, socklen_t size) {
  (void)fd; (void)level; (void)size;
  if(option == SO_BINDTOIFINDEX) { selected_interface=*(const int*)value; } return 0;
}
int dns_test_getsockopt(int fd, int level, int option, void* value, socklen_t* size) {
  (void)fd; (void)level; (void)option; (void)size; *(int*)value=0; return 0;
}
int dns_test_getpeername(int fd, struct sockaddr* address, socklen_t* size) {
  (void)fd; (void)size; *(struct sockaddr_in*)address=remote_address; return 0;
}
ssize_t dns_test_send(int fd, const void* data, size_t size, int flags) {
  (void)flags;
  if(fd == 3) { memcpy(request,data,size); request_size=size; queries++; return size; }
  if(size > 3) { size=3; }
  memcpy(tcp_request+tcp_request_size,data,size); tcp_request_size+=size; return size;
}
static size_t reply(uint8_t* packet, const uint8_t* query, size_t size) {
  memcpy(packet,query,size); packet[2]=0x81; packet[3]=0x80;
  if(mode == 3) { packet[3]|=3; return size; }
  char name[256]; size_t offset=12; TEST_ASSERT_EQUAL_INT(0,dns_name(query,size,&offset,name));
  unsigned type=dns_read16(query+offset); bool alias=mode==6 && !strcmp(name,"alias.test");
  packet[7]=1; packet[size++]=0xc0; packet[size++]=0x0c;
  dns_write16(packet+size,alias ? 5 : type); dns_write16(packet+size+2,1);
  memset(packet+size+4,0,4); packet[size+7]=1;
  const uint8_t ptr[]={4,'h','o','s','t',4,'t','e','s','t',0};
  const uint8_t target[]={5,'f','i','n','a','l',4,'t','e','s','t',0};
  const uint8_t ip[]={192,0,2,42};
  unsigned length=alias ? sizeof(target) : type==DNS_PTR ? sizeof(ptr) : 4;
  dns_write16(packet+size+8,length); size+=10;
  memcpy(packet+size,alias ? target : type==DNS_PTR ? ptr : ip,length); size+=length;
  if(mode==5) { packet[size-length-11]=size-length-12; } // owner self-pointer
  return size;
}
ssize_t dns_test_recvfrom(int fd, void* data, size_t capacity, int flags, struct sockaddr* source, socklen_t* size) {
  (void)fd; (void)flags;
  if(mode==2 || mode==8) { errno=mode==8 ? EINTR : EAGAIN; return -1; }
  *(struct sockaddr_in*)source=remote_address; *size=sizeof(remote_address);
  uint8_t packet[512]; size_t length;
  if(mode==1 || mode==7) { memcpy(packet,request,request_size); packet[2]=0x83; length=request_size; }
  else { length=reply(packet,request,request_size); }
  if(mode==4 && read_attempt++==0) { ((struct sockaddr_in*)source)->sin_port++; }
  else if(mode==4 && read_attempt==2) { packet[0]^=1; read_attempt++; }
  TEST_ASSERT_TRUE(length<=capacity); memcpy(data,packet,length); return length;
}
ssize_t dns_test_recv(int fd, void* data, size_t size, int flags) {
  (void)fd; (void)flags;
  if(!tcp_response_size) {
    TEST_ASSERT_EQUAL_UINT(tcp_request_size-2,dns_read16(tcp_request));
    size_t length=reply(tcp_response+2,tcp_request+2,tcp_request_size-2);
    dns_write16(tcp_response,mode==7 ? 5000 : length); tcp_response_size=length+2;
  }
  if(size>3) { size=3; }
  if(size>tcp_response_size-tcp_offset) { size=tcp_response_size-tcp_offset; }
  memcpy(data,tcp_response+tcp_offset,size); tcp_offset+=size; return size;
}
void setUp(void) {
  allocation_calls=allocation_fail=0;
  fake_time=1000; mode=queries=tcp_queries=sockets_live=read_attempt=auto_reads=selected_interface=0;
  auto_server=0x0a000203; auto_source=0x0a00020f; bound_source=0;
  menios_resolver_configure(NULL,0); previous_count=0; memset(previous_servers,0,sizeof(previous_servers));
}
void tearDown(void) { TEST_ASSERT_EQUAL_UINT(0,sockets_live); }
static int resolve_name(const char* name) {
  struct addrinfo* result=NULL, hints={.ai_family=AF_INET,.ai_socktype=SOCK_STREAM,.ai_flags=AI_CANONNAME};
  int rc=getaddrinfo(name,"53",&hints,&result);
  if(!rc) {
    TEST_ASSERT_NOT_NULL(result); TEST_ASSERT_NULL(result->ai_next);
    TEST_ASSERT_EQUAL_HEX32(0xc000022a,ntohl(((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr));
    TEST_ASSERT_EQUAL_UINT(53,ntohs(((struct sockaddr_in*)result->ai_addr)->sin_port)); freeaddrinfo(result);
  } else { TEST_ASSERT_NULL(result); }
  return rc;
}
static void test_resolver_numeric_api_and_errors(void) {
  struct addrinfo* result; struct addrinfo hints={.ai_flags=AI_NUMERICHOST};
  TEST_ASSERT_EQUAL_INT(0,getaddrinfo("127.0.0.1","80",&hints,&result));
  TEST_ASSERT_NOT_NULL(result->ai_next); TEST_ASSERT_EQUAL_INT(SOCK_STREAM,result->ai_socktype);
  char host[256], service[6];
  TEST_ASSERT_EQUAL_INT(0,getnameinfo(result->ai_addr,result->ai_addrlen,host,sizeof(host),service,sizeof(service),NI_NUMERICHOST));
  TEST_ASSERT_EQUAL_STRING("127.0.0.1",host); TEST_ASSERT_EQUAL_STRING("80",service); freeaddrinfo(result);
  TEST_ASSERT_EQUAL_INT(EAI_NONAME,getaddrinfo("example.test","80",&hints,&result));
  TEST_ASSERT_EQUAL_INT(EAI_SERVICE,getaddrinfo("127.0.0.1","http",NULL,&result));
  hints.ai_family=99; TEST_ASSERT_EQUAL_INT(EAI_FAMILY,getaddrinfo("127.0.0.1",NULL,&hints,&result));
  hints=(struct addrinfo){.ai_flags=AI_PASSIVE,.ai_socktype=SOCK_DGRAM};
  TEST_ASSERT_EQUAL_INT(0,getaddrinfo(NULL,"0",&hints,&result));
  TEST_ASSERT_EQUAL_UINT(0,((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr); freeaddrinfo(result);
  TEST_ASSERT_EQUAL_UINT(0,queries);
  allocation_fail=allocation_calls+2; // Fail the second stream/datagram result.
  TEST_ASSERT_EQUAL_INT(EAI_MEMORY,getaddrinfo("127.0.0.1","80",NULL,&result));
  TEST_ASSERT_NULL(result);
}
static void test_resolver_cache_ttl_policy_and_manual_override(void) {
  TEST_ASSERT_EQUAL_INT(0,resolve_name("example.test")); TEST_ASSERT_EQUAL_UINT(1,queries);
  TEST_ASSERT_EQUAL_UINT(1,selected_interface); TEST_ASSERT_EQUAL_HEX32(htonl(auto_source),bound_source);
  TEST_ASSERT_EQUAL_INT(0,resolve_name("Example.Test.")); TEST_ASSERT_EQUAL_UINT(1,queries);
  fake_time+=1100; TEST_ASSERT_EQUAL_INT(0,resolve_name("example.test")); TEST_ASSERT_EQUAL_UINT(2,queries);
  auto_server++; TEST_ASSERT_EQUAL_INT(0,resolve_name("example.test")); TEST_ASSERT_EQUAL_UINT(3,queries);
  auto_source++; TEST_ASSERT_EQUAL_INT(0,resolve_name("example.test")); TEST_ASSERT_EQUAL_UINT(4,queries);
  auto_server=0; TEST_ASSERT_EQUAL_INT(EAI_AGAIN,resolve_name("example.test"));
  struct sockaddr_in manual={.sin_family=AF_INET,.sin_addr={htonl(0x7f000001)},.sin_port=htons(5353)};
  unsigned before=auto_reads; TEST_ASSERT_EQUAL_INT(0,menios_resolver_configure(&manual,1));
  TEST_ASSERT_EQUAL_INT(0,resolve_name("example.test")); TEST_ASSERT_EQUAL_UINT(before,auto_reads);
  TEST_ASSERT_EQUAL_UINT(5353,ntohs(remote_address.sin_port));
  TEST_ASSERT_EQUAL_INT(-1,menios_resolver_configure(NULL,1));
  manual.sin_addr.s_addr=htonl(0x7f000002);
  TEST_ASSERT_EQUAL_INT(-1,menios_resolver_configure(&manual,1));
  TEST_ASSERT_EQUAL_INT(EINVAL,errno);
}
static void test_resolver_tcp_framing_source_checks_and_cname(void) {
  mode=1; TEST_ASSERT_EQUAL_INT(0,resolve_name("tcp.test")); TEST_ASSERT_EQUAL_UINT(1,tcp_queries);
  mode=4; TEST_ASSERT_EQUAL_INT(0,resolve_name("source.test")); TEST_ASSERT_TRUE(read_attempt>=3);
  mode=6; unsigned before=queries; TEST_ASSERT_EQUAL_INT(0,resolve_name("alias.test"));
  TEST_ASSERT_EQUAL_UINT(before+2,queries);
}
static void test_resolver_negative_timeout_malformed_and_ptr(void) {
  mode=3; TEST_ASSERT_EQUAL_INT(EAI_NONAME,resolve_name("missing.test")); TEST_ASSERT_EQUAL_UINT(1,queries);
  mode=2; uint64_t start=fake_time; TEST_ASSERT_EQUAL_INT(EAI_AGAIN,resolve_name("timeout.test"));
  TEST_ASSERT_EQUAL_UINT64(2000,fake_time-start); TEST_ASSERT_EQUAL_UINT(3,queries);
  mode=5; TEST_ASSERT_EQUAL_INT(EAI_FAIL,resolve_name("bad.test"));
  mode=7; TEST_ASSERT_EQUAL_INT(EAI_FAIL,resolve_name("big.test"));
  mode=8; TEST_ASSERT_EQUAL_INT(EAI_SYSTEM,resolve_name("signal.test")); TEST_ASSERT_EQUAL_INT(EINTR,errno);
  mode=0; struct sockaddr_in address={.sin_family=AF_INET,.sin_addr={htonl(0xc0000201)}}; char host[256];
  TEST_ASSERT_EQUAL_INT(0,getnameinfo((void*)&address,sizeof(address),host,sizeof(host),NULL,0,NI_NAMEREQD));
  TEST_ASSERT_EQUAL_STRING("host.test",host);
  TEST_ASSERT_EQUAL_INT(EAI_OVERFLOW,getnameinfo((void*)&address,sizeof(address),host,3,NULL,0,NI_NUMERICHOST));
}
int main(void) {
  UNITY_BEGIN(); RUN_TEST(test_resolver_numeric_api_and_errors); RUN_TEST(test_resolver_cache_ttl_policy_and_manual_override);
  RUN_TEST(test_resolver_tcp_framing_source_checks_and_cname); RUN_TEST(test_resolver_negative_timeout_malformed_and_ptr);
  return UNITY_END();
}
