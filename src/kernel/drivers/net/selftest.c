#include <kernel/netdev.h>

#ifdef MENIOS_NET_SELFTEST
#include <kernel/thread.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <string.h>

static kthread_t selftest_thread;

static int netdev_selftest(void* arg) {
  (void)arg;
  netdev_t* dev = netdev_get(0);
  if(dev == NULL) {
    serial_printf("NETTEST FAIL: no interface\n");
    return 1;
  }
  uint8_t sent[NETDEV_FRAME_MAX];
  uint8_t received[NETDEV_FRAME_MAX];
  const uint8_t host_mac[6] = {0x02, 0, 0, 0, 0, 1};
  const uint8_t test_mac[6] = {0x02, 0, 0, 0, 0, 2};
  // Exercise MAC filter programming and preserve that address across reset.
  if(netdev_set_mac(dev, test_mac) != 0) {
    serial_printf("NETTEST FAIL: set MAC\n");
    return 1;
  }
  ksleep(1000);
  for(unsigned sequence = 0; sequence < 192; sequence++) {
    if(sequence == 96 && netdev_reset(dev) != 0) {
      serial_printf("NETTEST FAIL: reset\n");
      return 1;
    }
    size_t length = sequence % 3 == 0 ? 60 : (sequence % 3 == 1 ? 512 : NETDEV_FRAME_MAX);
    for(size_t i = 0; i < length; i++) {
      sent[i] = (uint8_t)(sequence + i);
    }
    memcpy(sent, host_mac, 6);
    memcpy(sent + 6, test_mac, 6);
    sent[12] = 0x88;
    sent[13] = 0xb5;  // Local experimental EtherType; no IP stack required.
    sent[14] = (uint8_t)sequence;
    int result;
    uint64_t start = ns_from_boot();
    do {
      result = netdev_transmit(dev, sent, length);
      if(result == -EAGAIN || result == -ENETDOWN) {
        ksleep(5);
      }
    } while((result == -EAGAIN || result == -ENETDOWN) && ns_from_boot() - start < 5000000000ull);
    if(result != 0) {
      serial_printf("NETTEST FAIL: TX seq=%u error=%d\n", sequence, result);
      return 1;
    }
    bool matched = false;
    start = ns_from_boot();
    while(ns_from_boot() - start < 5000000000ull) {
      size_t size;
      result = netdev_receive(dev, received, sizeof(received), &size);
      if(result == 0) {
        if(size != length || memcmp(received, test_mac, 6) || memcmp(received + 6, host_mac, 6) ||
           memcmp(received + 12, sent + 12, length - 12)) {
          serial_printf("NETTEST FAIL: RX payload seq=%u len=%u\n", sequence, (unsigned)size);
          return 1;
        }
        matched = true;
        break;
      }
      ksleep(5);
    }
    if(!matched) {
      serial_printf("NETTEST FAIL: RX timeout seq=%u\n", sequence);
      return 1;
    }
  }
  ksleep(50);
  netdev_stats_t stats;
  netdev_get_stats(dev, &stats);
  serial_printf("NETTEST stats tx=%llu rx=%llu irq=%llu errors=%llu/%llu dropped=%llu/%llu resets=%llu link=%llu\n",
                (unsigned long long)stats.tx_packets, (unsigned long long)stats.rx_packets,
                (unsigned long long)stats.interrupts, (unsigned long long)stats.tx_errors,
                (unsigned long long)stats.rx_errors, (unsigned long long)stats.tx_dropped,
                (unsigned long long)stats.rx_dropped, (unsigned long long)stats.resets,
                (unsigned long long)stats.link_changes);
  if(stats.tx_packets != 192 || stats.rx_packets != 192 || stats.interrupts == 0 ||
     stats.tx_errors || stats.rx_errors || stats.tx_dropped || stats.rx_dropped || stats.resets != 1) {
    serial_printf("NETTEST FAIL: counters\n");
    return 1;
  }
  serial_printf("NETTEST PASS: 192 frames, ring wraparound, MAC change, reset and IRQ delivery\n");
  return 0;
}
#endif

void netdev_selftest_start(void) {
#ifdef MENIOS_NET_SELFTEST
  if(kthread_create(&selftest_thread, "net-selftest", netdev_selftest, NULL) != 0) {
    serial_printf("NETTEST FAIL: could not start thread\n");
  }
#endif
}
