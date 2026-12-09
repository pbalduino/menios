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
#include "../src/kernel/net/tcp.c"
#include "../src/kernel/net/tcp_socket.c"
static void socket_wait_test_cycle(void);
#include "../src/kernel/net/socket_wait.c"
static unsigned tcp_wait_cycles, tcp_cycle_mode;
void enable_interrupts(void) {}
void disable_interrupts(void) {}
void proc_request_yield(void) {}
void proc_mark_ready(proc_info_p proc) { proc->state = PROC_STATE_READY; }
int char_device_register(char_device_t* dev) { (void)dev; return 0; }
static void socket_wait_test_cycle(void) {
  tcp_wait_cycles++; now += 5000000;
  if(tcp_cycle_mode == 1) { pending = true; }
  if(tcp_cycle_mode) { tcp_loop_count = 0; }
  net_tcp_poll(); socket_wait_poll();
}
void setUp(void) {
  socket_base_setup(); tcp_wait_cycles = tcp_cycle_mode = delivered_signal = 0;
  memset(devices, 0, sizeof(devices)); device_count = 0;
  memset(configs, 0, sizeof(configs)); memset(neighbors, 0, sizeof(neighbors));
  memset(route_used, 0, sizeof(route_used)); memset(handlers, 0, sizeof(handlers));
  memset(error_handlers, 0, sizeof(error_handlers));
  memset(tcp_endpoints, 0, sizeof(tcp_endpoints)); memset(tcp_sockets, 0, sizeof(tcp_sockets));
  tcp_active_pcbs = tcp_bound_pcbs = tcp_tw_pcbs = NULL; tcp_listen_pcbs.pcbs = NULL;
  tcp_initialized = false; tcp_loop_head = tcp_loop_count = 0;
  net_ipv4_initialize(); net_tcp_initialize();
  TEST_ASSERT_EQUAL_INT(0, socket_protocol_register(&tcp_protocol));
}
void tearDown(void) { socket_base_teardown(); }
static struct sockaddr_in tcp_address(unsigned port) {
  struct sockaddr_in address = {.sin_family=AF_INET};
  net_write32((uint8_t*)&address.sin_addr.s_addr, 0x7f000001);
  net_write16((uint8_t*)&address.sin_port, port); return address;
}
static int tcp_open(int flags) { return call(SYS_SOCKET, AF_INET, SOCK_STREAM | flags, 0, 0, 0, 0); }
static int tcp_listener(unsigned port, int flags) {
  int fd = tcp_open(flags); TEST_ASSERT_TRUE(fd >= 0);
  struct sockaddr_in address = tcp_address(port);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_BIND, fd, (uintptr_t)&address, sizeof(address), 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, call(SYS_LISTEN, fd, 3, 0, 0, 0, 0)); return fd;
}
static int tcp_connect_to(unsigned port, int flags) {
  int fd = tcp_open(flags); TEST_ASSERT_TRUE(fd >= 0);
  struct sockaddr_in address = tcp_address(port);
  TEST_ASSERT_EQUAL_INT(flags & O_NONBLOCK ? -EINPROGRESS : 0,
    call(SYS_CONNECT, fd, (uintptr_t)&address, sizeof(address), 0, 0, 0)); return fd;
}
static void test_stream_connect_accept_partial_io_and_names(void) {
  int listener = tcp_listener(9000, 0), client = tcp_connect_to(9000, SOCK_NONBLOCK);
  struct sockaddr_in peer; socklen_t length = sizeof(peer);
  int server = call(SYS_ACCEPT, listener, (uintptr_t)&peer, (uintptr_t)&length, 0, 0, 0);
  TEST_ASSERT_TRUE(server >= 0); TEST_ASSERT_TRUE(tcp_wait_cycles > 0);
  TEST_ASSERT_EQUAL_HEX32(tcp_address(0).sin_addr.s_addr, peer.sin_addr.s_addr);
  TEST_ASSERT_EQUAL_INT(O_RDWR, socket_file_flags(current->files[server].file, F_GETFL, 0));
  struct sockaddr_in local; length = sizeof(local);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_GETSOCKNAME, client, (uintptr_t)&local, (uintptr_t)&length, 0, 0, 0));
  TEST_ASSERT_EQUAL_MEMORY(&local, &peer, sizeof(local));
  uint8_t bytes[20000], result[10000]; memset(bytes, 42, sizeof(bytes));
  TEST_ASSERT_EQUAL_INT(8192, call(SYS_SENDTO, client, (uintptr_t)bytes, sizeof(bytes), 0, 0, 0));
  // read() must return available data instead of waiting to fill all 10000 bytes.
  int n = file_read(current->files[server].file, result, sizeof(result));
  TEST_ASSERT_TRUE(n > 0 && n <= 8192); TEST_ASSERT_EQUAL_MEMORY(bytes, result, n);
  TEST_ASSERT_EQUAL_INT(0, file_read(current->files[server].file, NULL, 0));
  TEST_ASSERT_EQUAL_INT(0, file_write(current->files[server].file, NULL, 0));
  TEST_ASSERT_EQUAL_INT(0, call(SYS_SOCKET_SHUTDOWN, client, SHUT_WR, 0, 0, 0, 0));
  delivered_signal = 0;
  TEST_ASSERT_EQUAL_INT(-EPIPE, call(SYS_SENDTO, client, (uintptr_t)bytes, 1, MSG_NOSIGNAL, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, delivered_signal);
  TEST_ASSERT_EQUAL_INT(-EPIPE, file_write(current->files[client].file, bytes, 1));
  TEST_ASSERT_EQUAL_INT(SIGPIPE, delivered_signal);
  net_tcp_poll();
  while(file_read(current->files[server].file, result, sizeof(result)) > 0) {}
  TEST_ASSERT_EQUAL_INT(2, file_write(current->files[server].file, "ok", 2)); net_tcp_poll();
  TEST_ASSERT_EQUAL_INT(2, call(SYS_RECVFROM, client, (uintptr_t)result, sizeof(result), 0, 0, 0));
}
static void test_stream_scatter_partial_peek_and_validation(void) {
  int listener = tcp_listener(9000, 0), client = tcp_connect_to(9000, 0);
  int server = call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0); TEST_ASSERT_TRUE(server >= 0);
  char first[6000], second[6000], buffer[8192]; memset(first, 'a', sizeof(first)); memset(second, 'b', sizeof(second));
  struct iovec vec[2] = {{first, sizeof(first)}, {second, sizeof(second)}};
  struct msghdr msg = {.msg_iov=vec,.msg_iovlen=2};
  TEST_ASSERT_EQUAL_INT(8192, call(SYS_SENDMSG, client, (uintptr_t)&msg, 0, 0, 0, 0));
  net_tcp_poll();
  vec[0] = (struct iovec){buffer, 4000}; vec[1] = (struct iovec){buffer + 4000, 4192};
  TEST_ASSERT_EQUAL_INT(8192, call(SYS_RECVMSG, server, (uintptr_t)&msg, MSG_PEEK, 0, 0, 0));
  TEST_ASSERT_EQUAL_MEMORY(first, buffer, 6000); TEST_ASSERT_EQUAL_MEMORY(second, buffer + 6000, 2192);
  TEST_ASSERT_EQUAL_INT(0, msg.msg_flags);
  msg.msg_controllen = 1;
  TEST_ASSERT_EQUAL_INT(-EOPNOTSUPP, call(SYS_RECVMSG, server, (uintptr_t)&msg, 0, 0, 0, 0));
  msg.msg_controllen = 0;
  TEST_ASSERT_EQUAL_INT(-EOPNOTSUPP, call(SYS_RECVMSG, server, (uintptr_t)&msg, MSG_TRUNC, 0, 0, 0));
  touch_ok = false;
  TEST_ASSERT_EQUAL_INT(-EFAULT, call(SYS_RECVMSG, server, (uintptr_t)&msg, 0, 0, 0, 0)); touch_ok = true;
  TEST_ASSERT_EQUAL_INT(8192, call(SYS_RECVMSG, server, (uintptr_t)&msg, 0, 0, 0, 0));
}
static void test_stream_accept_resource_failures_preserve_queue(void) {
  int listener = tcp_listener(9000, SOCK_NONBLOCK);
  TEST_ASSERT_EQUAL_INT(-EAGAIN, call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0));
  tcp_connect_to(9000, 0);
  tcp_socket_t* state = endpoint(listener)->transport;
  struct sockaddr_in peer; socklen_t length = sizeof(peer);
  touch_ok = false;
  TEST_ASSERT_EQUAL_INT(-EFAULT, call(SYS_ACCEPT, listener, (uintptr_t)&peer, (uintptr_t)&length, 0, 0, 0));
  touch_ok = true; TEST_ASSERT_EQUAL_UINT(1, state->endpoint->count);
  fail_at = allocations + 1;
  TEST_ASSERT_EQUAL_INT(-ENOMEM, call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0));
  fail_at = 0; TEST_ASSERT_EQUAL_UINT(1, state->endpoint->count);
  file_t* regular = file_create(NULL, NULL, 0); int last = -1;
  for(;;) { int fd = proc_file_install(current, regular, 0); if(fd < 0) { break; } last = fd; }
  file_unref(regular);
  TEST_ASSERT_EQUAL_INT(-EMFILE, call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0));
  TEST_ASSERT_EQUAL_UINT(1, state->endpoint->count);
  proc_file_close(current, last);
  TEST_ASSERT_TRUE(call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0) >= 0);
}
static void test_stream_signals_timeout_errors_and_shared_lifetime(void) {
  int listener = tcp_listener(9000, 0);
  tcp_cycle_mode = 1;
  TEST_ASSERT_EQUAL_INT(-EINTR, call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0));
  pending = false; tcp_cycle_mode = 0;
  struct timeval timeout = {.tv_usec=10000};
  TEST_ASSERT_EQUAL_INT(0, call(SYS_SETSOCKOPT, listener, SOL_SOCKET, SO_RCVTIMEO,
                              (uintptr_t)&timeout, sizeof(timeout), 0));
  TEST_ASSERT_EQUAL_INT(-EAGAIN, call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0));
  int missing = tcp_open(SOCK_NONBLOCK); struct sockaddr_in destination = tcp_address(7777);
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, call(SYS_CONNECT, missing, (uintptr_t)&destination, sizeof(destination), 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(-EALREADY, call(SYS_CONNECT, missing, (uintptr_t)&destination, sizeof(destination), 0, 0, 0));
  net_tcp_poll(); int error = 0; socklen_t size = sizeof(error);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_GETSOCKOPT, missing, SOL_SOCKET, SO_ERROR, (uintptr_t)&error, (uintptr_t)&size, 0));
  TEST_ASSERT_EQUAL_INT(ECONNREFUSED, error);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_GETSOCKOPT, missing, SOL_SOCKET, SO_ERROR, (uintptr_t)&error, (uintptr_t)&size, 0));
  TEST_ASSERT_EQUAL_INT(0, error);
  int client = tcp_connect_to(9000, 0), server = call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0);
  TEST_ASSERT_TRUE(server >= 0);
  int duplicate = proc_file_dup(current, client, -1, false); TEST_ASSERT_TRUE(duplicate >= 0);
  proc_file_table_clone(&child, current);
  proc_file_close(current, client); proc_file_close(current, duplicate);
  TEST_ASSERT_EQUAL_INT(2, file_write(child.files[client].file, "ok", 2)); net_tcp_poll();
  char data[2]; TEST_ASSERT_EQUAL_INT(2, file_read(current->files[server].file, data, 2));
  TEST_ASSERT_EQUAL_MEMORY("ok", data, 2);
  tcp_cycle_mode = 1;
  TEST_ASSERT_EQUAL_INT(-EINTR, file_read(current->files[server].file, data, 2));
  pending = false; tcp_cycle_mode = 0;
}
static void test_stream_connect_deadline_and_interrupt(void) {
  tcp_listener(9000, 0);
  struct sockaddr_in destination = tcp_address(9000);
  int fd = tcp_open(0); struct timeval timeout = {.tv_usec=10000};
  TEST_ASSERT_EQUAL_INT(0, call(SYS_SETSOCKOPT, fd, SOL_SOCKET, SO_SNDTIMEO,
                              (uintptr_t)&timeout, sizeof(timeout), 0));
  tcp_cycle_mode = 2;
  TEST_ASSERT_EQUAL_INT(-EINPROGRESS, call(SYS_CONNECT, fd, (uintptr_t)&destination, sizeof(destination), 0, 0, 0));
  TEST_ASSERT_TRUE(tcp_wait_cycles >= 2);
  socklen_t size = sizeof(destination);
  TEST_ASSERT_EQUAL_INT(-ENOTCONN, call(SYS_GETPEERNAME, fd, (uintptr_t)&destination, (uintptr_t)&size, 0, 0, 0));
  proc_file_close(current, fd); tcp_cycle_mode = 1;
  fd = tcp_open(0); destination = tcp_address(9000);
  TEST_ASSERT_EQUAL_INT(-EINTR, call(SYS_CONNECT, fd, (uintptr_t)&destination, sizeof(destination), 0, 0, 0));
  pending = false; tcp_cycle_mode = 0;
}

#ifndef MENIOS_TEST_REAL_POLL
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_stream_connect_deadline_and_interrupt);
  RUN_TEST(test_stream_connect_accept_partial_io_and_names);
  RUN_TEST(test_stream_scatter_partial_peek_and_validation);
  RUN_TEST(test_stream_accept_resource_failures_preserve_queue);
  RUN_TEST(test_stream_signals_timeout_errors_and_shared_lifetime);
  return UNITY_END();
}

#endif
