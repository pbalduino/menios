#include <kernel/tcp.h>
#ifdef MENIOS_TCP_SELFTEST
#include <kernel/ipv4.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>
#include <errno.h>
// Opt-in boot harness; normal builds have no endpoint or test device.
void net_tcp_selftest_poll(void) {
  static net_tcp_t *listener, *client, *server;
  static unsigned sent, received, phase;
  static uint64_t deadline;
  if(phase == 4) { return; }
  uint64_t flags = net_lock();
  if(!phase) {
    listener = net_tcp_open_locked(); client = net_tcp_open_locked();
    if(!listener || !client || net_tcp_bind_locked(listener, 0, 19000, NET_LOOPBACK) ||
       net_tcp_listen_locked(listener, 2) || net_tcp_connect_locked(client, 0x7f000001, 19000) != -EINPROGRESS) {
      goto fail;
    }
    phase = 1; deadline = ns_from_boot() + 30000000000ull;
  }
  if((uint64_t)ns_from_boot() > deadline) { goto fail; }
  if(phase == 1) {
    int rc = net_tcp_status_locked(client);
    if(rc == -EINPROGRESS) { goto done; }
    if(rc) { goto fail; }
    server = net_tcp_accept_locked(listener);
    if(!server) { goto done; }
    phase = 2;
  }
  uint8_t data[997];
  if(phase == 2) {
    if(sent < 131072) {
      unsigned count = 131072 - sent;
      if(count > sizeof(data)) { count = sizeof(data); }
      for(unsigned i = 0; i < count; i++) { data[i] = (sent + i) * 13; }
      int rc = net_tcp_send_locked(client, data, count);
      if(rc > 0) { sent += rc; } else if(rc != -EAGAIN) { goto fail; }
    }
    int rc = net_tcp_receive_locked(server, data, sizeof(data), false);
    if(rc > 0) {
      for(int i = 0; i < rc; i++) { if(data[i] != (uint8_t)((received + i) * 13)) { goto fail; } }
      received += rc;
    } else if(rc != -EAGAIN) { goto fail; }
    if(received == 131072) {
      if(net_tcp_shutdown_locked(client, 1)) { goto fail; }
      phase = 3;
    }
  }
  if(phase == 3) {
    int rc = net_tcp_receive_locked(server, data, sizeof(data), false);
    if(rc == -EAGAIN) { goto done; }
    if(rc || net_tcp_send_locked(server, "ok", 2) != 2) { goto fail; }
    serial_printf("TCP KERNEL PASS: 128 KiB stream, backpressure, half-close\n");
    goto finish;
  }
  goto done;
fail:
  serial_printf("TCP KERNEL FAIL: phase=%u sent=%u received=%u\n", phase, sent, received);
finish:
  net_tcp_close_locked(listener); net_tcp_close_locked(client); net_tcp_close_locked(server); phase = 4;
done:
  net_unlock(flags);
}
#else
void net_tcp_selftest_poll(void) {}
#endif
