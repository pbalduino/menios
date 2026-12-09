#include <poll.h>
#include <unity.h>
#include <arpa/inet.h>
#include <menios/syscall.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>

static long called, args[6], returned;
long syscall(long number, ...) {
  called=number;
  unsigned count=0;
  switch(number) {
    case SYS_SOCKET_SHUTDOWN: case SYS_LISTEN: count=2; break;
    case SYS_GETSOCKOPT: case SYS_SETSOCKOPT: count=5; break;
    case SYS_SENDTO: case SYS_RECVFROM: count=6; break;
    default: count=3; break;
  }
  va_list ap; va_start(ap,number);
  for(unsigned i=0;i<count;i++) { args[i]=va_arg(ap,long); }
  va_end(ap);
  return returned;
}
void setUp(void) { called=returned=0; memset(args,0,sizeof(args)); errno=0; }
void tearDown(void) {}
static void test_ipv4_roundtrip_and_network_byte_order(void) {
  struct in_addr address;
  TEST_ASSERT_EQUAL_INT(1,inet_pton(AF_INET,"192.0.2.255",&address));
  const unsigned char expected[4]={192,0,2,255};
  TEST_ASSERT_EQUAL_MEMORY(expected,&address,4);
  char text[INET_ADDRSTRLEN];
  TEST_ASSERT_EQUAL_PTR(text,inet_ntop(AF_INET,&address,text,sizeof(text)));
  TEST_ASSERT_EQUAL_STRING("192.0.2.255",text);
  TEST_ASSERT_EQUAL_HEX32(0xc00002ff,ntohl(address.s_addr));
  TEST_ASSERT_EQUAL_HEX16(0x1234,ntohs(htons(0x1234)));
  uint16_t port=htons(0x1234); const unsigned char port_bytes[2]={0x12,0x34};
  TEST_ASSERT_EQUAL_MEMORY(port_bytes,&port,2);
  TEST_ASSERT_EQUAL_UINT32(0xffffffff,ntohl(htonl(0xffffffff)));
}
static void test_strict_parser_and_output_limits(void) {
  const char* invalid[]={"", "1", "1.2.3", "1.2.3.4.5", "256.0.0.1", "01.2.3.4", "+1.2.3.4",
    "1.2.3.4 ", " 1.2.3.4", "0x7f.0.0.1", "1..2.3", "999999999999999999.1.2.3"};
  uint32_t address=42;
  for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);i++) {
    TEST_ASSERT_EQUAL_INT(0,inet_pton(AF_INET,invalid[i],&address));
    TEST_ASSERT_EQUAL_UINT32(42,address);
  }
  TEST_ASSERT_EQUAL_INT(-1,inet_pton(99,"1.2.3.4",&address)); TEST_ASSERT_EQUAL_INT(EAFNOSUPPORT,errno);
  TEST_ASSERT_EQUAL_INT(1,inet_pton(AF_INET,"255.255.255.255",&address));
  char text[16]; memset(text,'x',sizeof(text));
  TEST_ASSERT_NULL(inet_ntop(AF_INET,&address,text,15)); TEST_ASSERT_EQUAL_INT(ENOSPC,errno);
  TEST_ASSERT_EQUAL_CHAR('x',text[0]);
  TEST_ASSERT_NOT_NULL(inet_ntop(AF_INET,&address,text,16)); TEST_ASSERT_EQUAL_STRING("255.255.255.255",text);
  TEST_ASSERT_NULL(inet_ntop(99,&address,text,16)); TEST_ASSERT_EQUAL_INT(EAFNOSUPPORT,errno);
}
static void test_socket_wrappers_abi_and_errno(void) {
  returned=-EPROTONOSUPPORT;
  TEST_ASSERT_EQUAL_INT(-1,socket(AF_INET,SOCK_DGRAM,0));
  TEST_ASSERT_EQUAL_INT(EPROTONOSUPPORT,errno); TEST_ASSERT_EQUAL_INT(SYS_SOCKET,called);
  TEST_ASSERT_EQUAL_INT(AF_INET,args[0]); TEST_ASSERT_EQUAL_INT(SOCK_DGRAM,args[1]);
  returned=7; TEST_ASSERT_EQUAL_INT(7,socket(AF_INET,SOCK_STREAM,6));
  struct sockaddr_in address={0}; socklen_t size=sizeof(address); char data[8]; returned=0;
  TEST_ASSERT_EQUAL_INT(0,bind(7,(void*)&address,size)); TEST_ASSERT_EQUAL_INT(SYS_BIND,called);
  TEST_ASSERT_EQUAL_PTR(&address,(void*)args[1]); TEST_ASSERT_EQUAL_UINT(size,args[2]);
  connect(7,(void*)&address,size); TEST_ASSERT_EQUAL_INT(SYS_CONNECT,called);
  getsockname(7,(void*)&address,&size); TEST_ASSERT_EQUAL_INT(SYS_GETSOCKNAME,called);
  getpeername(7,(void*)&address,&size); TEST_ASSERT_EQUAL_INT(SYS_GETPEERNAME,called);
  listen(7,3); TEST_ASSERT_EQUAL_INT(SYS_LISTEN,called); TEST_ASSERT_EQUAL_INT(3,args[1]);
  accept(7,(void*)&address,&size); TEST_ASSERT_EQUAL_INT(SYS_ACCEPT,called);
  shutdown(7,SHUT_WR); TEST_ASSERT_EQUAL_INT(SYS_SOCKET_SHUTDOWN,called); TEST_ASSERT_NOT_EQUAL(SYS_SHUTDOWN,called);
  getsockopt(7,SOL_SOCKET,SO_TYPE,data,&size); TEST_ASSERT_EQUAL_INT(SYS_GETSOCKOPT,called);
  TEST_ASSERT_EQUAL_PTR(&size,(void*)args[4]);
  setsockopt(7,SOL_SOCKET,SO_RCVTIMEO,data,8); TEST_ASSERT_EQUAL_INT(SYS_SETSOCKOPT,called);
  TEST_ASSERT_EQUAL_INT(8,args[4]);
  returned=8; TEST_ASSERT_EQUAL_INT(8,sendto(7,data,8,MSG_DONTWAIT,(void*)&address,size));
  TEST_ASSERT_EQUAL_INT(SYS_SENDTO,called); TEST_ASSERT_EQUAL_INT(MSG_DONTWAIT,args[3]);
  TEST_ASSERT_EQUAL_PTR(&address,(void*)args[4]); TEST_ASSERT_EQUAL_INT(size,args[5]);
  recvfrom(7,data,8,MSG_PEEK,(void*)&address,&size); TEST_ASSERT_EQUAL_INT(SYS_RECVFROM,called);
  TEST_ASSERT_EQUAL_PTR(&size,(void*)args[5]);
  send(7,data,8,0); TEST_ASSERT_EQUAL_INT(0,args[4]); TEST_ASSERT_EQUAL_INT(0,args[5]);
  recv(7,data,8,0); TEST_ASSERT_EQUAL_INT(0,args[4]); TEST_ASSERT_EQUAL_INT(0,args[5]);
  struct msghdr message={0};
  sendmsg(7,&message,MSG_DONTWAIT); TEST_ASSERT_EQUAL_INT(SYS_SENDMSG,called);
  TEST_ASSERT_EQUAL_PTR(&message,(void*)args[1]); TEST_ASSERT_EQUAL_INT(MSG_DONTWAIT,args[2]);
  recvmsg(7,&message,MSG_PEEK); TEST_ASSERT_EQUAL_INT(SYS_RECVMSG,called);
  TEST_ASSERT_EQUAL_PTR(&message,(void*)args[1]); TEST_ASSERT_EQUAL_INT(MSG_PEEK,args[2]);
  returned=0; fcntl(7,F_SETFL,O_NONBLOCK);
  TEST_ASSERT_EQUAL_INT(SYS_FCNTL,called); TEST_ASSERT_EQUAL_INT(F_SETFL,args[1]); TEST_ASSERT_EQUAL_INT(O_NONBLOCK,args[2]);
}
static void test_poll_wrapper_abi_and_errno(void) {
  struct pollfd f={7,POLLIN,0}; returned=1;
  TEST_ASSERT_EQUAL_INT(1,poll(&f,1,-1));
  TEST_ASSERT_EQUAL_INT(SYS_POLL,called); TEST_ASSERT_EQUAL_PTR(&f,(void*)args[0]);
  TEST_ASSERT_EQUAL_INT(1,args[1]); TEST_ASSERT_EQUAL_INT(-1,(int)args[2]);
  returned=-EINTR; TEST_ASSERT_EQUAL_INT(-1,poll(NULL,0,100)); TEST_ASSERT_EQUAL_INT(EINTR,errno);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_poll_wrapper_abi_and_errno);
  RUN_TEST(test_ipv4_roundtrip_and_network_byte_order);
  RUN_TEST(test_strict_parser_and_output_limits);
  RUN_TEST(test_socket_wrappers_abi_and_errno);
  return UNITY_END();
}
