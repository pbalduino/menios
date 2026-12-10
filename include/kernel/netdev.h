#ifndef MENIOS_INCLUDE_KERNEL_NETDEV_H
#define MENIOS_INCLUDE_KERNEL_NETDEV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel/spinlock.h>
#include <kernel/fs/devfs/devfs.h>

#define NETDEV_MAX_DEVICES 4
#define NETDEV_FRAME_MAX 1514  // Ethernet header + MTU 1500; hardware supplies/removes FCS.
#define NETDEV_RX_QUEUE_SIZE 32

typedef struct netdev netdev_t;
typedef struct {
  uint64_t tx_packets, tx_bytes, tx_errors, tx_dropped, tx_busy;
  uint64_t rx_packets, rx_bytes, rx_errors, rx_dropped, rx_overruns;
  uint64_t interrupts, link_changes, resets;
} netdev_stats_t;

typedef struct {
  // Called with the device lock held and local interrupts disabled. Never sleep.
  short (*tx_poll)(netdev_t* dev);
  int (*transmit)(netdev_t* dev, const void* frame, size_t length);
  int (*set_mac)(netdev_t* dev, const uint8_t mac[6]);
  int (*reset)(netdev_t* dev);
} netdev_ops_t;

struct netdev {
  char_device_t device;
  char name[8];
  uint8_t mac[6];
  bool link_up;
  bool running;
  spinlock_t lock;
  const netdev_ops_t* ops;
  void* driver;
  netdev_stats_t stats;
  file_t* raw_files;
  unsigned rx_head, rx_count;
  bool protocol_enabled;
  unsigned protocol_head, protocol_count;
  uint64_t protocol_dropped;
  struct {
    size_t length;
    uint8_t data[NETDEV_FRAME_MAX];
  } protocol_queue[NETDEV_RX_QUEUE_SIZE];
  struct {
    size_t length;
    uint8_t data[NETDEV_FRAME_MAX];
  } rx_queue[NETDEV_RX_QUEUE_SIZE];
};

// Boot-time registration only. Devices and their storage live until shutdown.
int netdev_register(netdev_t* dev);
size_t netdev_count(void);
netdev_t* netdev_get(size_t index);
bool netdev_valid_mac(const uint8_t mac[6]);
uint64_t netdev_lock(netdev_t* dev);
void netdev_unlock(netdev_t* dev, uint64_t flags);
int netdev_transmit(netdev_t* dev, const void* frame, size_t length);
// Nonblocking dequeue for a future protocol stack. A short buffer does not consume the frame.
int netdev_receive(netdev_t* dev, void* frame, size_t capacity, size_t* length);
int netdev_protocol_receive(netdev_t* dev, void* frame, size_t* length);
int netdev_set_mac(netdev_t* dev, const uint8_t mac[6]);
int netdev_reset(netdev_t* dev);
void netdev_get_stats(netdev_t* dev, netdev_stats_t* stats);
// Driver IRQ path: caller holds the device lock; copies data before recycling DMA storage.
void netdev_rx_enqueue_locked(netdev_t* dev, const void* frame, size_t length);
void netdev_selftest_start(void);

#endif
