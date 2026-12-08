#include <unity.h>
#include "../app/netctl/dhcp_client.c"
static dhcp_client_t client;
static unsigned sends, applies, clears, last_state;
static uint32_t destination;
static uint8_t sent[DHCP_PACKET_MAX], reply[DHCP_PACKET_MAX];
static size_t sent_length;
static int apply_result;
static net_dhcp_t installed;
static const uint8_t mac[6]={2,0,0,0,0,1};
static int capture(void* p, uint32_t ip, const void* data, size_t length) {
  (void)p; sends++; destination=ip; sent_length=length; memcpy(sent,data,length); return 0;
}
static int install(void* p, net_dhcp_t* lease) { (void)p; applies++; installed=*lease; return apply_result; }
static void remove_lease(void* p) { (void)p; clears++; }
static void state_changed(void* p, unsigned state) { (void)p; last_state=state; }
void setUp(void) {
  sends=applies=clears=last_state=0; apply_result=0;
  dhcp_ops_t ops={capture,install,remove_lease,state_changed};
  dhcp_init(&client,1,mac,12345,&ops,NULL); dhcp_tick(&client,0,true,7);
}
void tearDown(void) {}
static size_t response(unsigned type) {
  memset(reply,0,sizeof(reply)); reply[0]=2; reply[1]=1; reply[2]=6;
  write32(reply+4,client.xid); write32(reply+16,0x0a00030f); memcpy(reply+28,mac,6);
  write32(reply+236,COOKIE);
  size_t n=240; reply[n++]=53; reply[n++]=1; reply[n++]=type;
  n=option32(reply,n,54,0x0a000302);
  n=option32(reply,n,1,0xffffff00);
  n=option32(reply,n,3,0x0a000302);
  n=option32(reply,n,6,0x08080808);
  n=option32(reply,n,51,16);
  reply[n++]=255; return n;
}
static void acquire(uint64_t now) {
  size_t n=response(OFFER); dhcp_input(&client,reply,n,now);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_REQUESTING,client.state);
  dhcp_tick(&client,now,true,7);
  n=response(ACK); dhcp_input(&client,reply,n,now);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_BOUND,client.state);
}
static void test_acquire_renew_and_release(void) {
  TEST_ASSERT_EQUAL_UINT(1,sends); TEST_ASSERT_EQUAL_HEX32(UINT32_MAX,destination);
  TEST_ASSERT_EQUAL_UINT(0x80,sent[10]); TEST_ASSERT_EQUAL_HEX32(0,read32(sent+12));
  TEST_ASSERT_EQUAL_MEMORY(mac,sent+28,6); TEST_ASSERT_EQUAL_UINT(300,sent_length);
  acquire(10);
  TEST_ASSERT_EQUAL_UINT(1,applies); TEST_ASSERT_EQUAL_UINT(1,installed.interface);
  TEST_ASSERT_EQUAL_UINT(7,installed.link_changes); TEST_ASSERT_EQUAL_UINT(8,installed.renewal_seconds);
  TEST_ASSERT_EQUAL_UINT(14,installed.rebinding_seconds); TEST_ASSERT_EQUAL_HEX32(0x08080808,installed.dns[0]);
  uint32_t xid=client.xid;
  dhcp_tick(&client,8010,true,7);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_RENEWING,client.state); TEST_ASSERT_NOT_EQUAL(xid,client.xid);
  TEST_ASSERT_EQUAL_HEX32(0x0a000302,destination); TEST_ASSERT_EQUAL_HEX32(0x0a00030f,read32(sent+12));
  size_t n=response(ACK); dhcp_input(&client,reply,n,8100);
  TEST_ASSERT_EQUAL_UINT(2,applies); TEST_ASSERT_EQUAL_UINT64(24100,client.expires);
  dhcp_stop(&client,8200);
  TEST_ASSERT_EQUAL_UINT(RELEASE,sent[242]); TEST_ASSERT_EQUAL_UINT(NET_DHCP_OFF,last_state);
  TEST_ASSERT_EQUAL_UINT(0,client.lease.address);
}
static void test_malformed_and_unrelated_replies(void) {
  size_t n=response(OFFER);
  for(size_t i=0;i<n;i++) { dhcp_input(&client,reply,i,0); TEST_ASSERT_EQUAL_UINT(NET_DHCP_SELECTING,client.state); }
  const unsigned offsets[]={0,1,2,4,28,236,241,244,250,256,262,268};
  for(unsigned j=0;j<sizeof(offsets)/sizeof(offsets[0]);j++) {
    n=response(OFFER); reply[offsets[j]]=255;
    dhcp_input(&client,reply,n,0); TEST_ASSERT_EQUAL_UINT(NET_DHCP_SELECTING,client.state);
  }
  n=response(OFFER); n=option32(reply,n-1,54,0x0a000302); reply[n++]=255;
  dhcp_input(&client,reply,n,0); TEST_ASSERT_EQUAL_UINT(NET_DHCP_SELECTING,client.state);
  n=response(OFFER); write32(reply+270,0); // Zero lease.
  dhcp_input(&client,reply,n,0); TEST_ASSERT_EQUAL_UINT(NET_DHCP_SELECTING,client.state);
  TEST_ASSERT_EQUAL_UINT(0,applies);
  acquire(0);
  dhcp_tick(&client,8000,true,7);
  n=response(NAK); write32(reply+245,0x0a000399);
  dhcp_input(&client,reply,n,8001); TEST_ASSERT_EQUAL_UINT(NET_DHCP_RENEWING,client.state);
  n=response(ACK); write32(reply+16,0x0a000310);
  dhcp_input(&client,reply,n,8001); TEST_ASSERT_EQUAL_UINT(1,applies);
}
static void test_rebind_expire_and_link_restart(void) {
  acquire(0); dhcp_tick(&client,14000,true,7);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_REBINDING,client.state); TEST_ASSERT_EQUAL_HEX32(UINT32_MAX,destination);
  dhcp_tick(&client,16000,true,7);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_SELECTING,client.state); TEST_ASSERT_EQUAL_UINT(0,client.lease.address);
  TEST_ASSERT_EQUAL_UINT(0,read32(sent+12));
  acquire(16010);
  dhcp_tick(&client,16020,false,8);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_WAITING,client.state); TEST_ASSERT_EQUAL_UINT(0,client.lease.address);
  unsigned before=sends; dhcp_tick(&client,100000,false,8); TEST_ASSERT_EQUAL_UINT(before,sends);
  dhcp_tick(&client,100010,true,9); TEST_ASSERT_EQUAL_UINT(before+1,sends);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_SELECTING,client.state);
}
static void test_bounded_retry_nak_and_apply_failure(void) {
  for(unsigned i=0;i<4;i++) { dhcp_tick(&client,client.next,true,7); }
  TEST_ASSERT_EQUAL_UINT(4,sends); TEST_ASSERT_EQUAL_UINT(NET_DHCP_WAITING,client.state);
  uint32_t xid=client.xid;
  dhcp_tick(&client,client.next-1,true,7); TEST_ASSERT_EQUAL_UINT(4,sends);
  dhcp_tick(&client,client.next,true,7); TEST_ASSERT_EQUAL_UINT(5,sends); TEST_ASSERT_NOT_EQUAL(xid,client.xid);
  size_t n=response(OFFER); dhcp_input(&client,reply,n,client.next);
  n=response(NAK); uint64_t now=client.next; dhcp_input(&client,reply,n,now);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_WAITING,client.state); TEST_ASSERT_TRUE(client.next>=now+10000);
  dhcp_tick(&client,client.next,true,7);
  n=response(OFFER); dhcp_input(&client,reply,n,client.next);
  apply_result=-1; n=response(ACK); dhcp_input(&client,reply,n,client.next);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_WAITING,client.state); TEST_ASSERT_EQUAL_UINT(0,client.lease.address);
}
static void test_overloaded_options_and_invalid_timers(void) {
  size_t n=response(OFFER);
  // Move lease time into overloaded file field.
  memcpy(reply+108,reply+267,6); reply[114]=255;
  reply[267]=52; reply[268]=1; reply[269]=1; reply[270]=255;
  dhcp_input(&client,reply,271,0); TEST_ASSERT_EQUAL_UINT(NET_DHCP_REQUESTING,client.state);
  n=response(ACK); n=option32(reply,n-1,58,15); n=option32(reply,n,59,14); reply[n++]=255;
  dhcp_input(&client,reply,n,0); TEST_ASSERT_EQUAL_UINT(0,applies);
  n=response(ACK); write32(reply+269,UINT32_MAX); dhcp_input(&client,reply,n,0);
  TEST_ASSERT_EQUAL_UINT(NET_DHCP_BOUND,client.state); TEST_ASSERT_EQUAL_UINT64(UINT64_MAX,client.expires);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_acquire_renew_and_release);
  RUN_TEST(test_malformed_and_unrelated_replies);
  RUN_TEST(test_rebind_expire_and_link_restart);
  RUN_TEST(test_bounded_retry_nak_and_apply_failure);
  RUN_TEST(test_overloaded_options_and_invalid_timers);
  return UNITY_END();
}
