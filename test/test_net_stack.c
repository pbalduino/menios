#include <unity.h>
#include <stdlib.h>
#include <string.h>
#include "../src/kernel/drivers/net/netdev.c"
#include "../src/kernel/net/ethernet.c"
#include "../src/kernel/net/ipv4.c"

static netdev_t nic[2];
static uint64_t now;
static unsigned transmissions[2];
static uint8_t last[2][1514];
static size_t last_length[2];
uint64_t interrupts_save_disable(void) { return 0; }
void interrupts_restore(uint64_t flags) { (void)flags; }
useconds_t ns_from_boot(void) { return now; }
int char_device_register(char_device_t* d) { (void)d; return 0; }
void poll_file_notify(file_t* file, short events) { (void)file; (void)events; }
file_t* file_create(const file_ops_t* ops, void* data, uint32_t mode) {
  (void)ops; (void)data; (void)mode; return NULL;
}
static int transmit(netdev_t* dev, const void* data, size_t length) {
  unsigned n = dev == &nic[1];
  transmissions[n]++;
  memcpy(last[n], data, length);
  last_length[n] = length;
  return 0;
}
static const netdev_ops_t operations = {.transmit = transmit};
static const uint8_t peer[6] = {2, 0, 0, 0, 0, 1};
static uint32_t address(unsigned i) { return 0x0a00020f + (i << 8); }
static uint32_t remote(unsigned i) { return 0x0a000202 + (i << 8); }
void setUp(void) {
  policy_owner=NULL; memset(&policy_request,0,sizeof(policy_request)); memset(static_dns,0,sizeof(static_dns));
  memset(leases,0,sizeof(leases)); memset(route_owner,0,sizeof(route_owner));
  memset(nic, 0, sizeof(nic));
  memset(configs, 0, sizeof(configs));
  memset(neighbors, 0, sizeof(neighbors));
  memset(devices, 0, sizeof(devices));
  memset(transmissions, 0, sizeof(transmissions));
  device_count = 0;
  now = 1;
  memset(routes, 0, sizeof(routes));
  memset(route_used, 0, sizeof(route_used));
  memset(pings, 0, sizeof(pings));
  memset(handlers, 0, sizeof(handlers));
  memset(next_error, 0, sizeof(next_error));
  net_ipv4_initialize();
  for(unsigned i = 0; i < 2; i++) {
    nic[i].ops = &operations;
    nic[i].running = nic[i].link_up = true;
    nic[i].mac[0] = 2;
    nic[i].mac[5] = i + 10;
    TEST_ASSERT_EQUAL_INT(0, netdev_register(&nic[i]));
    net_config_t c = {.interface = i, .address = address(i), .netmask = 0xffffff00};
    TEST_ASSERT_EQUAL_INT(0, net_configure(&c));
  }
}
void tearDown(void) {}
static void arp_frame(uint8_t f[60], unsigned n, uint16_t op, uint32_t sender) {
  memset(f, 0, 60);
  memcpy(f, nic[n].mac, 6);
  memcpy(f + 6, peer, 6);
  net_write16(f + 12, NET_ETH_ARP);
  net_write16(f + 14, 1);
  net_write16(f + 16, NET_ETH_IPV4);
  f[18] = 6; f[19] = 4;
  net_write16(f + 20, op);
  memcpy(f + 22, peer, 6);
  net_write32(f + 28, sender);
  memcpy(f + 32, nic[n].mac, 6);
  net_write32(f + 38, address(n));
}
static int resolve(unsigned n, uint32_t ip) {
  net_neighbor_t q = {.interface = n, .address = ip};
  return net_neighbor(&q, true);
}
static void input(unsigned n, uint8_t* f, size_t length) {
  netdev_rx_enqueue_locked(&nic[n], f, length);
  net_stack_poll();
}
static void test_config_validation_and_reset(void) {
  net_config_t c = {.interface = 0, .address = 0x7f000001, .netmask = 0xffffff00};
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_configure(&c));
  c.address = address(0); c.netmask = 0xff00ff00;
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_configure(&c));
  c.netmask = 0xffffff00; c.address = 0x0a0002ff;
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_configure(&c));
  TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, remote(0)));
  c.address = c.netmask = 0;
  TEST_ASSERT_EQUAL_INT(0, net_configure(&c));
  TEST_ASSERT_FALSE(nic[0].protocol_enabled);
  TEST_ASSERT_EQUAL_INT(-EADDRNOTAVAIL, resolve(0, remote(0)));
  TEST_ASSERT_EQUAL_INT(NET_NEIGHBOR_EMPTY, neighbors[0][0].state);
}
static void test_resolution_is_per_interface_and_raw_readers_cannot_steal(void) {
  uint8_t f[60], raw[1514]; size_t length;
  for(unsigned i = 0; i < 2; i++) {
    TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(i, remote(i)));
    TEST_ASSERT_EQUAL_UINT(1, transmissions[i]);
    TEST_ASSERT_EQUAL_UINT(42, last_length[i]);
    TEST_ASSERT_EQUAL_HEX32(address(i), net_read32(last[i] + 28));
    arp_frame(f, i, 2, remote(i));
    netdev_rx_enqueue_locked(&nic[i], f, 60);
    TEST_ASSERT_EQUAL_INT(0, netdev_receive(&nic[i], raw, sizeof(raw), &length));
    net_stack_poll();
    TEST_ASSERT_EQUAL_INT(0, resolve(i, remote(i)));
    TEST_ASSERT_EQUAL_UINT(1, transmissions[i]);
    TEST_ASSERT_EQUAL_MEMORY(peer, neighbors[i][0].mac, 6);
  }
  TEST_ASSERT_EQUAL_INT(-EINVAL, resolve(1, remote(0)));
}
static void test_malformed_arp_cannot_poison_cache(void) {
  uint8_t f[60];
  TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, remote(0)));
  for(unsigned variant = 0; variant < 8; variant++) {
    arp_frame(f, 0, 2, remote(0));
    switch(variant) {
      case 0: f[18] = 5; break;
      case 1: f[16] = 0; break;
      case 2: f[22] ^= 2; break;
      case 3: f[38] ^= 1; break;
      case 4: f[32] ^= 2; break;
      case 5: f[21] = 9; break;
      case 6: f[0] ^= 2; break;
      case 7: break;
    }
    input(0, f, variant == 7 ? 41 : 60);
    TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, remote(0)));
  }
  arp_frame(f, 0, 2, remote(0)); input(0, f, 60);
  TEST_ASSERT_EQUAL_INT(0, resolve(0, remote(0)));
}
static void test_request_reply_probe_and_unsolicited_reply(void) {
  uint8_t f[60];
  arp_frame(f, 0, 2, remote(0)); input(0, f, 60);
  TEST_ASSERT_EQUAL_INT(NET_NEIGHBOR_EMPTY, neighbors[0][0].state);
  arp_frame(f, 0, 1, remote(0)); input(0, f, 60);
  TEST_ASSERT_EQUAL_INT(0, resolve(0, remote(0)));
  TEST_ASSERT_EQUAL_UINT(2, net_read16(last[0] + 20));
  TEST_ASSERT_EQUAL_MEMORY(peer, last[0], 6);
  arp_frame(f, 1, 1, 0); input(1, f, 60);
  TEST_ASSERT_EQUAL_UINT(0, net_read32(last[1] + 38));
  TEST_ASSERT_EQUAL_INT(NET_NEIGHBOR_EMPTY, neighbors[1][0].state);
}
static void test_expiry_retry_failure_and_capacity_are_bounded(void) {
  uint8_t f[60];
  TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, remote(0)));
  arp_frame(f, 0, 2, remote(0)); input(0, f, 60);
  now += ARP_LIFETIME;
  TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, remote(0)));
  for(unsigned i = 0; i < 3; i++) { now += SECOND; net_stack_poll(); }
  TEST_ASSERT_EQUAL_INT(-EHOSTUNREACH, resolve(0, remote(0)));
  TEST_ASSERT_EQUAL_UINT(4, transmissions[0]);
  now += 5 * SECOND;
  TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, remote(0)));
  for(unsigned i = 1; i < NET_ARP_ENTRIES; i++) {
    TEST_ASSERT_EQUAL_INT(-EAGAIN, resolve(0, 0x0a000220 + i));
  }
  TEST_ASSERT_EQUAL_INT(-ENOBUFS, resolve(0, 0x0a0002f0));
  nic[0].link_up = false;
  TEST_ASSERT_EQUAL_INT(-ENETDOWN, resolve(0, remote(0)));
}
static void test_raw_queue_pressure_does_not_block_protocols(void) {
  uint8_t f[60];
  arp_frame(f, 0, 1, remote(0));
  for(unsigned i = 0; i < NETDEV_RX_QUEUE_SIZE; i++) { input(0, f, 60); }
  unsigned before = transmissions[0];
  input(0, f, 60);
  TEST_ASSERT_EQUAL_UINT(before + 1, transmissions[0]);
  TEST_ASSERT_TRUE(nic[0].stats.rx_dropped > 0);
  for(unsigned i = 0; i <= NETDEV_RX_QUEUE_SIZE; i++) { netdev_rx_enqueue_locked(&nic[0], f, 60); }
  TEST_ASSERT_EQUAL_UINT(1, nic[0].protocol_dropped);
}

static void learn(unsigned n) {
  uint8_t f[60];
  arp_frame(f, n, 1, remote(n)); input(n, f, 60);
}
static size_t ip_frame(uint8_t* f, unsigned n, uint8_t protocol) {
  memset(f, 0, 64);
  memcpy(f, nic[n].mac, 6); memcpy(f + 6, peer, 6);
  net_write16(f + 12, NET_ETH_IPV4);
  uint8_t* p = f + 14;
  p[0] = 0x45; p[8] = 64; p[9] = protocol;
  net_write16(p + 2, 32);
  net_write32(p + 12, remote(n)); net_write32(p + 16, address(n));
  p[20] = 8; p[24] = 1; p[28] = 42;
  net_write16(p + 22, net_checksum(p + 20, 12));
  net_write16(p + 10, net_checksum(p, 20));
  return 46;
}
static void fix_ip_checksum(uint8_t* f) {
  f[24] = f[25] = 0;
  net_write16(f + 24, net_checksum(f + 14, 20));
}
static void test_ipv4_checksum_and_echo(void) {
  uint8_t f[64];
  TEST_ASSERT_EQUAL_HEX16(0xedff, net_checksum("\x12", 1));
  for(unsigned n = 0; n < 2; n++) {
    learn(n);
    size_t len = ip_frame(f, n, 1);
    unsigned before = transmissions[n];
    input(n, f, len);
    TEST_ASSERT_EQUAL_UINT(before + 1, transmissions[n]);
    TEST_ASSERT_EQUAL_HEX16(NET_ETH_IPV4, net_read16(last[n] + 12));
    TEST_ASSERT_EQUAL_HEX32(address(n), net_read32(last[n] + 26));
    TEST_ASSERT_EQUAL_HEX32(remote(n), net_read32(last[n] + 30));
    TEST_ASSERT_EQUAL_UINT(0, last[n][34]);
    TEST_ASSERT_EQUAL_UINT(42, last[n][42]);
    TEST_ASSERT_EQUAL_UINT(0, net_checksum(last[n] + 14, 20));
    TEST_ASSERT_EQUAL_UINT(0, net_checksum(last[n] + 34, 12));
  }
}
static void test_ipv4_rejects_malformed_fragments_and_foreign_packets(void) {
  uint8_t f[64];
  learn(0);
  unsigned before = transmissions[0];
  for(unsigned v = 0; v < 12; v++) {
    size_t len = ip_frame(f, 0, 1);
    switch(v) {
      case 0: f[14] = 0x46; break;
      case 1: f[20] = 0x20; break;
      case 2: f[21] = 1; break;
      case 3: f[20] = 0x80; break;
      case 4: f[22] = 0; break;
      case 5: f[17] = 19; break;
      case 6: f[17] = 100; break;
      case 7: f[26] = 127; break;
      case 8: f[33] = 99; break;
      case 9: f[29] = 255; break;
      case 10: f[35] = 1; break;
      case 11: break;
    }
    fix_ip_checksum(f);
    if(v == 11) { f[24] ^= 1; }
    input(0, f, len);
    TEST_ASSERT_EQUAL_UINT(before, transmissions[0]);
  }
}
static void test_routes_longest_prefix_default_and_reconfiguration(void) {
  net_route_t r = {.destination = remote(1)};
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_LOOKUP, &r));
  TEST_ASSERT_EQUAL_UINT(1, r.interface);
  r = (net_route_t){.index = 0, .interface = 0, .gateway = remote(0)};
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_SET, &r));
  r = (net_route_t){.index = 1, .interface = 1, .gateway = remote(1),
    .destination = 0xc0000200, .netmask = 0xffffff00, .metric = 10};
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_SET, &r));
  r.destination = 0xc0000201;
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_LOOKUP, &r));
  TEST_ASSERT_EQUAL_UINT(1, r.interface);
  r.destination = 0x08080808;
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_LOOKUP, &r));
  TEST_ASSERT_EQUAL_UINT(0, r.interface);
  r.destination = 0x0a0002ff;
  TEST_ASSERT_EQUAL_INT(-ENETUNREACH, net_route_control(NET_ROUTE_LOOKUP, &r));
  net_config_t c = {.interface = 1, .address = address(1), .netmask = 0xffffff00};
  TEST_ASSERT_EQUAL_INT(0, net_configure(&c));
  r.index = 1;
  TEST_ASSERT_EQUAL_INT(-ENOENT, net_route_control(NET_ROUTE_GET, &r));
  r = (net_route_t){.interface = 1, .gateway = remote(0)};
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_route_control(NET_ROUTE_SET, &r));
}
static void test_loopback_diagnostics_without_nic_and_lifetime(void) {
  device_count = 0;
  void* handle = net_ping_open();
  TEST_ASSERT_NOT_NULL(handle);
  net_ping_t ping = {.destination = IP_LOCAL, .timeout_ms = 100, .payload_size = 17};
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_START, &ping));
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_GET, &ping));
  TEST_ASSERT_EQUAL_INT(0, ping.result);
  TEST_ASSERT_EQUAL_UINT(0, transmissions[0]);
  net_ping_close(handle);
  void* slots[PING_SLOTS];
  for(unsigned i = 0; i < PING_SLOTS; i++) { slots[i] = net_ping_open(); TEST_ASSERT_NOT_NULL(slots[i]); }
  TEST_ASSERT_NULL(net_ping_open());
  for(unsigned i = 0; i < PING_SLOTS; i++) { net_ping_close(slots[i]); }
}
static void test_ping_timeout_mtu_and_configuration_cancel(void) {
  void* handle = net_ping_open();
  net_ping_t ping = {.destination = remote(0), .timeout_ms = 100, .payload_size = 1473};
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_ping_control(handle, NET_PING_START, &ping));
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, net_ipv4_send(remote(0), 17, NULL, 1481));
  ping.payload_size = 12;
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_START, &ping));
  TEST_ASSERT_EQUAL_INT(-EAGAIN, net_ping_control(handle, NET_PING_GET, &ping));
  now += 100000000; net_stack_poll();
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_GET, &ping));
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, ping.result);
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_START, &ping));
  net_config_t c = {.interface = 0};
  TEST_ASSERT_EQUAL_INT(0, net_configure(&c));
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_GET, &ping));
  TEST_ASSERT_EQUAL_INT(-ENETRESET, ping.result);
  net_ping_close(handle);
}
static void test_unknown_protocol_errors_are_rate_limited_and_not_broadcast(void) {
  uint8_t f[64];
  learn(0);
  size_t len = ip_frame(f, 0, 99);
  unsigned before = transmissions[0];
  input(0, f, len);
  TEST_ASSERT_EQUAL_UINT(before + 1, transmissions[0]);
  TEST_ASSERT_EQUAL_UINT(3, last[0][34]);
  TEST_ASSERT_EQUAL_UINT(2, last[0][35]);
  input(0, f, len);
  TEST_ASSERT_EQUAL_UINT(before + 1, transmissions[0]);
  now += 100000000;
  memset(f, 255, 6); input(0, f, len);
  TEST_ASSERT_EQUAL_UINT(before + 1, transmissions[0]);
}

static void test_ping_to_remote_prefix_matches_reply(void) {
  learn(0); learn(1);
  net_route_t r = {.index = 0, .interface = 0, .gateway = remote(0)};
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_SET, &r));
  r = (net_route_t){.index = 1, .interface = 1, .gateway = remote(1),
    .destination = 0xc0000200, .netmask = 0xffffff00};
  TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_SET, &r));
  void* handle = net_ping_open();
  net_ping_t ping = {.destination = 0xc0000263, .timeout_ms = 500, .payload_size = 63};
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_START, &ping));
  uint8_t f[1514];
  memcpy(f, last[1], last_length[1]);
  memcpy(f, nic[1].mac, 6); memcpy(f + 6, peer, 6);
  net_write32(f + 26, ping.destination); net_write32(f + 30, address(1));
  f[34] = 0; f[36] = f[37] = 0;
  net_write16(f + 36, net_checksum(f + 34, 71));
  fix_ip_checksum(f);
  input(1, f, last_length[1]);
  TEST_ASSERT_EQUAL_INT(0, net_ping_control(handle, NET_PING_GET, &ping));
  TEST_ASSERT_EQUAL_INT(0, ping.result);
  net_ping_close(handle);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_config_validation_and_reset);
  RUN_TEST(test_resolution_is_per_interface_and_raw_readers_cannot_steal);
  RUN_TEST(test_malformed_arp_cannot_poison_cache);
  RUN_TEST(test_request_reply_probe_and_unsolicited_reply);
  RUN_TEST(test_expiry_retry_failure_and_capacity_are_bounded);
  RUN_TEST(test_raw_queue_pressure_does_not_block_protocols);
  RUN_TEST(test_ipv4_checksum_and_echo);
  RUN_TEST(test_ipv4_rejects_malformed_fragments_and_foreign_packets);
  RUN_TEST(test_routes_longest_prefix_default_and_reconfiguration);
  RUN_TEST(test_loopback_diagnostics_without_nic_and_lifetime);
  RUN_TEST(test_ping_timeout_mtu_and_configuration_cancel);
  RUN_TEST(test_unknown_protocol_errors_are_rate_limited_and_not_broadcast);
  RUN_TEST(test_ping_to_remote_prefix_matches_reply);
  return UNITY_END();
}
