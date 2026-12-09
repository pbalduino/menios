#define main net_base_main
#define setUp net_base_setup
#define tearDown net_base_teardown
#include "test_net_stack.c"
#undef main
#undef setUp
#undef tearDown
#include "../src/kernel/net/tcp.c"
void setUp(void) {
  net_base_setup();
  memset(tcp_endpoints, 0, sizeof(tcp_endpoints));
  tcp_active_pcbs = tcp_bound_pcbs = tcp_tw_pcbs = NULL; tcp_listen_pcbs.pcbs = NULL;
  tcp_loop_count = tcp_loop_head = 0; tcp_initialized = false;
  net_tcp_initialize();
}
void tearDown(void) {
  for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
    if(tcp_endpoints[i].allocated) { net_tcp_close_locked(&tcp_endpoints[i]); }
  }
}
static void test_tcp_loopback_stream(void) {
  net_tcp_t* listener = net_tcp_open_locked();
  TEST_ASSERT_NOT_NULL(listener);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_bind_locked(listener, 0, 9000, NET_LOOPBACK));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_listen_locked(listener, 2));
  net_tcp_t* client = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(client, 0x7f000001, 9000));
  net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_status_locked(client));
  net_tcp_t* server = net_tcp_accept_locked(listener);
  TEST_ASSERT_NOT_NULL(server);
  TEST_ASSERT_EQUAL_INT(5, net_tcp_send_locked(client, "hello", 5));
  net_tcp_poll();
  char data[10] = {0};
  TEST_ASSERT_EQUAL_INT(3, net_tcp_receive_locked(server, data, 3, true));
  TEST_ASSERT_EQUAL_MEMORY("hel", data, 3);
  TEST_ASSERT_EQUAL_INT(5, net_tcp_receive_locked(server, data, 10, false));
  TEST_ASSERT_EQUAL_MEMORY("hello", data, 5);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_shutdown_locked(client, 1));
  net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_receive_locked(server, data, 10, false));
  TEST_ASSERT_EQUAL_INT(2, net_tcp_send_locked(server, "ok", 2));
  net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(2, net_tcp_receive_locked(client, data, 10, false));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_shutdown_locked(server, 1));
  net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_receive_locked(client, data, 10, false));
  for(unsigned i = 0; i < 600; i++) { now += 250000000ull; net_tcp_poll(); }
  TEST_ASSERT_NULL(client->pcb); TEST_ASSERT_NULL(server->pcb);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_receive_locked(server, data, 10, false));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_receive_locked(client, data, 10, false));
}

static void advance(unsigned ticks) {
  for(unsigned i = 0; i < ticks; i++) { now += 250000000ull; net_tcp_poll(); }
}
static net_tcp_t* listen_at(unsigned port, unsigned backlog) {
  net_tcp_t* listener = net_tcp_open_locked(); TEST_ASSERT_NOT_NULL(listener);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_bind_locked(listener, 0, port, NET_LOOPBACK));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_listen_locked(listener, backlog)); return listener;
}
static void test_tcp_loss_large_transfer_and_zero_window(void) {
  net_tcp_t* listener = listen_at(9000, 2), *client = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(client, 0x7f000001, 9000));
  tcp_loop_count = 0; // Lose the SYN; timer must retransmit it.
  advance(28);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_status_locked(client));
  net_tcp_t* server = net_tcp_accept_locked(listener); TEST_ASSERT_NOT_NULL(server);
  uint8_t buffer[8192], received[701];
  for(unsigned i = 0; i < sizeof(buffer); i++) { buffer[i] = i * 13; }
  unsigned sent = 0, read = 0;
  // Fill the receive window and sender queue before the receiver consumes data.
  for(unsigned i = 0; i < 50; i++) {
    int n = net_tcp_send_locked(client, buffer, sizeof(buffer));
    if(n > 0) { sent += n; } else { TEST_ASSERT_EQUAL_INT(-EAGAIN, n); }
    advance(1);
  }
  TEST_ASSERT_EQUAL_UINT(NET_TCP_BUFFER, server->used);
  TEST_ASSERT_EQUAL_INT(-EAGAIN, net_tcp_send_locked(client, buffer, sizeof(buffer)));
  for(unsigned tries = 0; read < 131072 && tries < 10000; tries++) {
    if(sent < 131072) {
      size_t n = 131072 - sent;
      size_t part = sizeof(buffer) - sent % sizeof(buffer);
      if(n > part) { n = part; }
      int rc = net_tcp_send_locked(client, buffer + sent % sizeof(buffer), n);
      if(rc > 0) { sent += rc; } else { TEST_ASSERT_EQUAL_INT(-EAGAIN, rc); }
    }
    int rc = net_tcp_receive_locked(server, received, sizeof(received), false);
    if(rc > 0) {
      for(int i = 0; i < rc; i++) { TEST_ASSERT_EQUAL_UINT8((read + i) * 13, received[i]); }
      read += rc;
    } else { TEST_ASSERT_EQUAL_INT(-EAGAIN, rc); }
    advance(1);
  }
  TEST_ASSERT_EQUAL_UINT(131072, sent); TEST_ASSERT_EQUAL_UINT(sent, read);
}
static void peer_segment(uint32_t sequence, uint32_t ack, unsigned flags, const void* data,
                         size_t length, unsigned window, unsigned mss) {
  uint8_t packet[1480] = {0}, pseudo[1492] = {0};
  unsigned header = mss ? 24 : 20;
  net_write16(packet, 5000); net_write16(packet + 2, 9000);
  net_write32(packet + 4, sequence); net_write32(packet + 8, ack);
  packet[12] = (header / 4) << 4; packet[13] = flags; net_write16(packet + 14, window);
  if(mss) { packet[20] = 2; packet[21] = 4; net_write16(packet + 22, mss); }
  if(length) { memcpy(packet + header, data, length); }
  net_write32(pseudo, remote(0)); net_write32(pseudo + 4, address(0));
  pseudo[9] = 6; net_write16(pseudo + 10, header + length);
  memcpy(pseudo + 12, packet, header + length);
  net_write16(packet + 16, net_checksum(pseudo, 12 + header + length));
  tcp_packet(0, remote(0), address(0), packet, header + length);
}
static net_tcp_t* peer_open(uint32_t sequence) {
  net_tcp_t* listener = listen_at(9000, 2);
  neighbors[0][0] = (arp_entry_t){.address=remote(0),.state=NET_NEIGHBOR_REACHABLE,
    .deadline=now+ARP_LIFETIME,.mac={2,0,0,0,0,1}};
  peer_segment(sequence, 0, TCP_SYN, NULL, 0, 8192, 128);
  TEST_ASSERT_EQUAL_UINT(TCP_SYN | TCP_ACK, last[0][47]);
  uint32_t ack = net_read32(last[0] + 38) + 1;
  peer_segment(sequence + 1, ack, TCP_ACK, NULL, 0, 8192, 0);
  net_tcp_t* server = net_tcp_accept_locked(listener); TEST_ASSERT_NOT_NULL(server); return server;
}
static void test_tcp_reorder_duplicate_wraparound_and_reset(void) {
  uint32_t base = 0xfffffffa;
  net_tcp_t* server = peer_open(base - 1);
  uint32_t ack = server->pcb->snd_nxt;
  peer_segment(base + 6, ack, TCP_ACK, "world!", 6, 8192, 0);
  char data[32] = {0};
  TEST_ASSERT_EQUAL_INT(-EAGAIN, net_tcp_receive_locked(server, data, sizeof(data), false));
  peer_segment(base, ack, TCP_ACK, "hello ", 6, 8192, 0);
  peer_segment(base, ack, TCP_ACK, "hello ", 6, 8192, 0);
  TEST_ASSERT_EQUAL_INT(12, net_tcp_receive_locked(server, data, sizeof(data), false));
  TEST_ASSERT_EQUAL_MEMORY("hello world!", data, 12);
  TEST_ASSERT_EQUAL_INT(-EAGAIN, net_tcp_receive_locked(server, data, sizeof(data), false));
  // Off-window reset cannot kill the connection; an exact reset must.
  peer_segment(base + 100000, ack, TCP_RST, NULL, 0, 8192, 0);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_status_locked(server));
  peer_segment(base + 12, ack, TCP_RST, NULL, 0, 8192, 0);
  TEST_ASSERT_EQUAL_INT(-ECONNRESET, net_tcp_status_locked(server));
}
static void test_tcp_mss_ack_validation_and_retransmission(void) {
  net_tcp_t* server = peer_open(100);
  uint8_t data[128]; memset(data, 42, sizeof(data));
  TEST_ASSERT_EQUAL_INT(128, net_tcp_send_locked(server, data, sizeof(data)));
  TEST_ASSERT_EQUAL_UINT(182, last_length[0]); // Ethernet + IPv4 + TCP + MSS payload.
  uint32_t sequence = net_read32(last[0] + 38);
  TEST_ASSERT_EQUAL_MEMORY(data, last[0] + 54, 128);
  peer_segment(101, sequence + 5000, TCP_ACK, NULL, 0, 8192, 0);
  TEST_ASSERT_NOT_NULL(server->pcb->unacked);
  unsigned before = transmissions[0]; advance(28);
  TEST_ASSERT_TRUE(transmissions[0] > before);
  TEST_ASSERT_EQUAL_UINT32(sequence, net_read32(last[0] + 38));
  peer_segment(101, sequence + 128, TCP_ACK, NULL, 0, 8192, 0);
  TEST_ASSERT_NULL(server->pcb->unacked);
}
static void test_tcp_limits_backlog_timeout_and_close(void) {
  net_tcp_t* listener = listen_at(9000, 1), *a = net_tcp_open_locked(), *b = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(a, 0x7f000001, 9000)); net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(b, 0x7f000001, 9000)); net_tcp_poll();
  TEST_ASSERT_EQUAL_UINT(1, listener->count);
  net_tcp_close_locked(listener); net_tcp_poll();
  // Closing an unaccepted child releases its queue and terminates the peer.
  TEST_ASSERT_EQUAL_UINT(0, listener->count);
  net_tcp_t* missing = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(missing, 0x7f000001, 7777)); net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(-ECONNREFUSED, net_tcp_status_locked(missing));
  net_tcp_t* timed = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(timed, remote(0), 9001));
  advance(800);
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, net_tcp_status_locked(timed));
  // Allocate to the fixed endpoint limit; reclaimed PCBs do not create extra handles.
  unsigned count = 0;
  while(net_tcp_open_locked()) { count++; TEST_ASSERT_TRUE(count <= NET_TCP_ENDPOINTS); }
  TEST_ASSERT_TRUE(count > 0); TEST_ASSERT_NULL(net_tcp_open_locked());
}
static void test_tcp_malformed_and_reconfiguration(void) {
  net_tcp_t* server = peer_open(100);
  uint8_t bad[24] = {0}; net_write16(bad, 5000); net_write16(bad + 2, 9000); bad[12] = 0xf0;
  tcp_packet(0, remote(0), address(0), bad, sizeof(bad));
  TEST_ASSERT_EQUAL_UINT(0, server->used);
  net_config_t config = {.interface=0}; TEST_ASSERT_EQUAL_INT(0, net_configure(&config));
  net_tcp_poll(); TEST_ASSERT_EQUAL_INT(-EADDRNOTAVAIL, net_tcp_status_locked(server));
}
static void test_tcp_bound_source_selects_its_route(void) {
  for(unsigned i = 0; i < 2; i++) {
    net_route_t route = {.index=i,.interface=i,.gateway=remote(i),.metric=i};
    TEST_ASSERT_EQUAL_INT(0, net_route_control(NET_ROUTE_SET, &route));
    neighbors[i][0] = (arp_entry_t){.address=remote(i),.state=NET_NEIGHBOR_REACHABLE,
      .deadline=now+ARP_LIFETIME,.mac={2,0,0,0,0,1}};
  }
  net_tcp_t* client = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_bind_locked(client, address(1), 9000, NET_LOOPBACK));
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(client, 0xc0000202, 53));
  TEST_ASSERT_EQUAL_UINT(0, transmissions[0]); TEST_ASSERT_EQUAL_UINT(1, transmissions[1]);
  TEST_ASSERT_EQUAL_HEX32(address(1), net_read32(last[1] + 26));
}
static net_tcp_row_t* snapshot_row(net_tcp_snapshot_t* snapshot, unsigned port, unsigned state) {
  for(unsigned i = 0; i < snapshot->count; i++) {
    if(snapshot->rows[i].local_port == port && snapshot->rows[i].state == state) { return &snapshot->rows[i]; }
  }
  return NULL;
}
static void test_tcp_snapshot_lifecycle_and_queues(void) {
  net_tcp_snapshot_t snapshot;
  memset(&snapshot, 0xa5, sizeof(snapshot)); snapshot.version = NET_TCP_SNAPSHOT_VERSION;
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot)); TEST_ASSERT_EQUAL_UINT(0, snapshot.count);
  for(unsigned i = 0; i < sizeof(snapshot.rows); i++) {
    TEST_ASSERT_EQUAL_UINT8(0, ((uint8_t*)snapshot.rows)[i]);
  }
  snapshot.version = 99;
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_EQUAL_INT(-EINVAL, net_tcp_snapshot(NULL)); snapshot.version = NET_TCP_SNAPSHOT_VERSION;
  net_tcp_t* listener = listen_at(9000, 2), *client = net_tcp_open_locked();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_bind_locked(client, 0x7f000001, 9001, NET_LOOPBACK));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 9000, NET_TCP_STATE_LISTEN));
  TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 9001, NET_TCP_STATE_BOUND));
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, net_tcp_connect_locked(client, 0x7f000001, 9000));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 9001, NET_TCP_STATE_SYN_SENT));
  net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_EQUAL_UINT(3, snapshot.count);
  TEST_ASSERT_EQUAL_UINT(1, snapshot_row(&snapshot, 9000, NET_TCP_STATE_LISTEN)->pending);
  net_tcp_t* server = net_tcp_accept_locked(listener); TEST_ASSERT_NOT_NULL(server);
  TEST_ASSERT_EQUAL_INT(5, net_tcp_send_locked(client, "hello", 5));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_EQUAL_UINT(5, snapshot_row(&snapshot, 9001, NET_TCP_STATE_ESTABLISHED)->send_bytes);
  net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  net_tcp_row_t* row = snapshot_row(&snapshot, 9000, NET_TCP_STATE_ESTABLISHED);
  TEST_ASSERT_NOT_NULL(row); TEST_ASSERT_EQUAL_UINT(5, row->receive_bytes);
  TEST_ASSERT_EQUAL_HEX32(0x7f000001, row->local_address);
  TEST_ASSERT_EQUAL_HEX32(0x7f000001, row->peer_address); TEST_ASSERT_EQUAL_UINT(9001, row->peer_port);
  TEST_ASSERT_EQUAL_UINT(0, row->reserved);
  TEST_ASSERT_EQUAL_UINT(0, snapshot_row(&snapshot, 9000, NET_TCP_STATE_LISTEN)->pending);
  char data[5]; TEST_ASSERT_EQUAL_INT(5, net_tcp_receive_locked(server, data, 5, false));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_shutdown_locked(client, 1)); net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 9000, NET_TCP_STATE_CLOSE_WAIT));
  TEST_ASSERT_EQUAL_INT(0, net_tcp_shutdown_locked(server, 1)); net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 9001, NET_TCP_STATE_TIME_WAIT));
  net_tcp_close_locked(client); net_tcp_close_locked(server); net_tcp_close_locked(listener);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 9001, NET_TCP_STATE_TIME_WAIT));
  advance(600);
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot)); TEST_ASSERT_EQUAL_UINT(0, snapshot.count);
}
static void test_tcp_snapshot_full_endpoint_table(void) {
  for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
    net_tcp_t* ep = net_tcp_open_locked(); TEST_ASSERT_NOT_NULL(ep);
    TEST_ASSERT_EQUAL_INT(0, net_tcp_bind_locked(ep, 0, 10000+i, NET_LOOPBACK));
    if(i < 16) { TEST_ASSERT_EQUAL_INT(0, net_tcp_listen_locked(ep, 1)); }
  }
  net_tcp_snapshot_t snapshot = {.version = NET_TCP_SNAPSHOT_VERSION};
  TEST_ASSERT_EQUAL_INT(0, net_tcp_snapshot(&snapshot));
  TEST_ASSERT_EQUAL_UINT(NET_TCP_ENDPOINTS, snapshot.count);
  for(unsigned i = 0; i < NET_TCP_ENDPOINTS; i++) {
    TEST_ASSERT_NOT_NULL(snapshot_row(&snapshot, 10000+i, i < 16 ? NET_TCP_STATE_LISTEN : NET_TCP_STATE_BOUND));
  }
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_tcp_snapshot_lifecycle_and_queues);
  RUN_TEST(test_tcp_snapshot_full_endpoint_table);
  RUN_TEST(test_tcp_bound_source_selects_its_route);
  RUN_TEST(test_tcp_loopback_stream);
  RUN_TEST(test_tcp_loss_large_transfer_and_zero_window);
  RUN_TEST(test_tcp_reorder_duplicate_wraparound_and_reset);
  RUN_TEST(test_tcp_mss_ack_validation_and_retransmission);
  RUN_TEST(test_tcp_limits_backlog_timeout_and_close);
  RUN_TEST(test_tcp_malformed_and_reconfiguration);
  return UNITY_END();
}
