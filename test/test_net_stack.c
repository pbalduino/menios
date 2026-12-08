#include <unity.h>
#include <stdlib.h>
#include <string.h>
#include "../src/kernel/drivers/net/netdev.c"
#include "../src/kernel/net/ethernet.c"

static netdev_t nic[2];
static uint64_t now;
static unsigned transmissions[2];
static uint8_t last[2][1514];
static size_t last_length[2];
uint64_t interrupts_save_disable(void) { return 0; }
void interrupts_restore(uint64_t flags) { (void)flags; }
useconds_t ns_from_boot(void) { return now; }
int char_device_register(char_device_t* d) { (void)d; return 0; }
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
  memset(nic, 0, sizeof(nic));
  memset(configs, 0, sizeof(configs));
  memset(neighbors, 0, sizeof(neighbors));
  memset(devices, 0, sizeof(devices));
  memset(transmissions, 0, sizeof(transmissions));
  device_count = 0;
  now = 1;
  ipv4_input = NULL;
  config_changed = NULL;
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
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_config_validation_and_reset);
  RUN_TEST(test_resolution_is_per_interface_and_raw_readers_cannot_steal);
  RUN_TEST(test_malformed_arp_cannot_poison_cache);
  RUN_TEST(test_request_reply_probe_and_unsolicited_reply);
  RUN_TEST(test_expiry_retry_failure_and_capacity_are_bounded);
  RUN_TEST(test_raw_queue_pressure_does_not_block_protocols);
  return UNITY_END();
}
