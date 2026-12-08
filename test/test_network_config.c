#include <unity.h>
#include <string.h>
#include "../app/netctl/network_config.c"
void setUp(void) {}
void tearDown(void) {}
static void test_valid_policy_and_defaults(void) {
  const char* text=" # comment\r\nversion = 1 ; format\n[eth0]\nmethod=dhcp\ndns=1.1.1.1, 8.8.8.8\n"
    "[eth1]\nmethod=static\naddress=10.0.3.15\nnetmask=255.255.255.0\ngateway=10.0.3.2\nmetric=50\n"
    "[eth2]\nmethod=disabled\n";
  net_policy_t policy; network_error_t error;
  TEST_ASSERT_EQUAL_INT(0,network_parse(text,strlen(text),&policy,&error));
  TEST_ASSERT_EQUAL_UINT(1,policy.version); TEST_ASSERT_EQUAL_UINT(NET_METHOD_DHCP,policy.interfaces[0].method);
  TEST_ASSERT_EQUAL_UINT(100,policy.interfaces[0].metric); TEST_ASSERT_EQUAL_UINT(2,policy.interfaces[0].dns_count);
  TEST_ASSERT_EQUAL_HEX32(0x08080808,policy.interfaces[0].dns[1]);
  TEST_ASSERT_EQUAL_UINT(NET_METHOD_STATIC,policy.interfaces[1].method);
  TEST_ASSERT_EQUAL_HEX32(0x0a00030f,policy.interfaces[1].address);
  TEST_ASSERT_EQUAL_UINT(50,policy.interfaces[1].metric);
  TEST_ASSERT_EQUAL_UINT(NET_METHOD_DISABLED,policy.interfaces[2].method);
  TEST_ASSERT_EQUAL_UINT(0,policy.interfaces[2].metric);
  TEST_ASSERT_EQUAL_UINT(NET_METHOD_KEEP,policy.interfaces[3].method);
}
static void test_reject_invalid_complete_files(void) {
  const char* invalid[]={
    "", "version=2", "[eth0]\nmethod=dhcp", "version=1\nversion=1", "version=1\n[eth4]\nmethod=dhcp",
    "version=1\n[eth0]\n", "version=1\n[eth0]\nmethod=dhcp\n[eth0]\nmethod=dhcp",
    "version=1\n[eth0]\nmethod=dhcp\nmethod=dhcp", "version=1\n[eth0]\nmethod=auto",
    "version=1\n[eth0]\nmethod=dhcp\naddress=10.0.2.15", "version=1\n[eth0]\nmethod=disabled\ndns=1.1.1.1",
    "version=1\n[eth0]\nmethod=dhcp\nunknown=1", "version=1\n[eth0]\nmethod=dhcp\nmetric=-1",
    "version=1\n[eth0]\nmethod=dhcp\nmetric=65536", "version=1\n[eth0]\nmethod=dhcp\ndns=1.2.3.256",
    "version=1\n[eth0]\nmethod=dhcp\ndns=1.1.1.1,", "version=1\n[eth0]\nmethod=dhcp\ndns=224.0.0.1",
    "version=1\n[eth0]\nmethod=dhcp\ndns=1.1.1.1,2.2.2.2,3.3.3.3,4.4.4.4",
    "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15",
    "version=1\n[eth0]\nmethod=static\naddress=10.0.2.0\nnetmask=255.255.255.0",
    "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\nnetmask=255.0.255.0",
    "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\nnetmask=255.255.255.0\ngateway=10.0.3.2",
    "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\nnetmask=255.255.255.0\ngateway=10.0.2.255",
    "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\nnetmask=255.255.255.0\ngateway=0.0.0.0",
    "version=1\n[eth0]\nmethod=dhcp\n[eth1]\nmethod=static\naddress=broken\n"
  };
  for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++) {
    net_policy_t policy; network_error_t error;
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1,network_parse(invalid[i],strlen(invalid[i]),&policy,&error),invalid[i]);
    TEST_ASSERT_NOT_NULL(error.message); TEST_ASSERT_TRUE(error.line>=1);
  }
}
static void test_bounds_and_line_diagnostics(void) {
  net_policy_t policy; network_error_t error;
  const char* text="version=1\n[eth2]\nmethod=dhcp\ndns=bad\n";
  TEST_ASSERT_EQUAL_INT(-1,network_parse(text,strlen(text),&policy,&error));
  TEST_ASSERT_EQUAL_UINT(4,error.line); TEST_ASSERT_EQUAL_INT(2,error.interface);
  char long_line[NETWORK_LINE_MAX+2]; memset(long_line,'#',sizeof(long_line));
  TEST_ASSERT_EQUAL_INT(-1,network_parse(long_line,sizeof(long_line),&policy,&error));
  TEST_ASSERT_EQUAL_UINT(1,error.line);
  TEST_ASSERT_EQUAL_INT(-1,network_parse("",NETWORK_FILE_MAX+1,&policy,&error));
  const char nul[]="version=1\n\0[eth0]";
  TEST_ASSERT_EQUAL_INT(-1,network_parse(nul,sizeof(nul)-1,&policy,&error));
  TEST_ASSERT_EQUAL_UINT(2,error.line);
}
int main(void) {
  UNITY_BEGIN(); RUN_TEST(test_valid_policy_and_defaults);
  RUN_TEST(test_reject_invalid_complete_files); RUN_TEST(test_bounds_and_line_diagnostics); return UNITY_END();
}
