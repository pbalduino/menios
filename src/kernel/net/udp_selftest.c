#include <kernel/udp.h>
#ifdef MENIOS_UDP_SELFTEST
#include <kernel/ipv4.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <string.h>
// Opt-in internal endpoint harness. No test syscall or device exists in production.
void net_udp_selftest_poll(void) {
  static file_t* file;
  static unsigned interface, phase;
  static bool sent, finished;
  static uint64_t deadline;
  static uint8_t payload[UDP_PAYLOAD_MAX];
  if(finished) { return; }
  if(!file) {
    if(!interface && !phase) { socket_protocol_register(&udp_protocol); memset(payload, 42, sizeof(payload)); }
    if(socket_file_create(AF_INET, SOCK_DGRAM, 0, &file)) { goto fail; }
    struct sockaddr_in local = {.sin_family=AF_INET};
    net_write16((uint8_t*)&local.sin_port, 9000);
    if(socket_bind_endpoint(file->private_data, &local)) { goto fail; }
    udp_interface(file->private_data, interface, true);
    deadline = ns_from_boot() + 10000000000ull;
  }
  socket_endpoint_t* socket = file->private_data;
  struct sockaddr_in peer = {.sin_family=AF_INET};
  net_write32((uint8_t*)&peer.sin_addr.s_addr, phase ? 0x0a000202+(interface<<8) : 0xffffffff);
  net_write16((uint8_t*)&peer.sin_port, 9001);
  size_t length = phase == 0 ? 17 : phase == 1 ? 0 : UDP_PAYLOAD_MAX;
  if(!sent) {
    int64_t rc = udp_protocol.send(socket, payload, length, &peer);
    if(rc == -EAGAIN) { return; }
    if(rc != (int64_t)length) { serial_printf("UDP CHECK send=%ld\n",rc); goto fail; }
    sent = true;
  }
  uint8_t reply[UDP_PAYLOAD_MAX];
  int64_t rc = udp_protocol.receive(socket, reply, sizeof(reply), 0, &peer);
  if(rc == -EAGAIN && (uint64_t)ns_from_boot() < deadline) { return; }
  if(rc != (int64_t)length || memcmp(reply,payload,length)) { goto fail; }
  serial_printf("UDP CHECK interface=%u phase=%u bytes=%u\n",interface,phase,(unsigned)length);
  sent = false;
  if(++phase == 1) {
    net_config_t c = {.interface=interface,.address=0x0a00020f+(interface<<8),.netmask=0xffffff00};
    if(net_configure(&c)) { goto fail; }
  }
  if(phase == 3) {
    file_unref(file); file = NULL; phase = 0;
    if(++interface == 2) { finished=true; serial_printf("UDP KERNEL PASS\n"); }
  }
  return;
fail:
  finished=true;
  if(file) { file_unref(file); file=NULL; }
  serial_printf("UDP KERNEL FAIL interface=%u phase=%u\n",interface,phase);
}
#else
void net_udp_selftest_poll(void) {}
#endif
