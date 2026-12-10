#include <kernel/poll.h>
#include <kernel/drivers/net/e1000.h>
#include <kernel/dma.h>
#include <kernel/irq.h>
#include <kernel/netdev.h>
#include <kernel/serial.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <string.h>

#include "e1000_regs.h"

#define E1000_RESET_TIMEOUT_NS (100ull * 1000 * 1000)
#define E1000_TX_TIMEOUT_NS (5ull * 1000 * 1000 * 1000)
#define PCI_COMMAND_INTX_DISABLE (1u << 10)

typedef struct {
  netdev_t net;
  pci_device_location_t pci;
  volatile uint32_t* regs;
  dma_buffer_t rx_ring, tx_ring, rx_buffers, tx_buffers;
  volatile e1000_rx_desc_t* rx;
  volatile e1000_tx_desc_t* tx;
  unsigned rx_next, tx_next, tx_clean, tx_pending;
  bool rx_discard;
  uint64_t tx_started[E1000_RING_SIZE];
  struct irq_handle* irq_handle;
} e1000_t;

static e1000_t controllers[NETDEV_MAX_DEVICES];
static size_t controller_count;

static uint32_t e1000_read(e1000_t* nic, unsigned reg) {
  return nic->regs[reg / 4];
}

static void e1000_write(e1000_t* nic, unsigned reg, uint32_t value) {
  nic->regs[reg / 4] = value;
}

static void e1000_flush(e1000_t* nic) {
  (void)e1000_read(nic, E1000_STATUS);
}

static uint32_t e1000_pci_read(e1000_t* nic, unsigned reg) {
  return pci_config_read_segment(nic->pci.segment, nic->pci.bus, nic->pci.device, nic->pci.function, reg);
}

static void e1000_pci_write(e1000_t* nic, unsigned reg, uint32_t value) {
  pci_config_write_segment(nic->pci.segment, nic->pci.bus, nic->pci.device, nic->pci.function, reg, value);
}

static int e1000_hw_reset(e1000_t* nic) {
  e1000_write(nic, E1000_IMC, 0xffffffff);
  e1000_write(nic, E1000_RCTL, 0);
  e1000_write(nic, E1000_TCTL, 0);
  e1000_flush(nic);
  e1000_write(nic, E1000_CTRL, e1000_read(nic, E1000_CTRL) | E1000_CTRL_RST);
  uint64_t start = ns_from_boot();
  while(e1000_read(nic, E1000_CTRL) & E1000_CTRL_RST) {
    if(ns_from_boot() - start >= E1000_RESET_TIMEOUT_NS) {
      return -ETIMEDOUT;
    }
    spinlock_cpu_relax();
  }
  // Allow EEPROM auto-read to restore the receive address after MAC reset.
  start = ns_from_boot();
  while(ns_from_boot() - start < 1000000ull) {
    spinlock_cpu_relax();
  }
  e1000_write(nic, E1000_IMC, 0xffffffff);
  (void)e1000_read(nic, E1000_ICR);
  return 0;
}

static void e1000_write_mac(e1000_t* nic, const uint8_t mac[6]) {
  uint32_t low = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                 ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
  uint32_t high = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8) | (1u << 31);
  e1000_write(nic, E1000_RAL, low);
  e1000_write(nic, E1000_RAH, high);
  e1000_flush(nic);
}

static void e1000_configure_rings(e1000_t* nic) {
  memset(nic->rx_ring.virt, 0, nic->rx_ring.size);
  memset(nic->tx_ring.virt, 0, nic->tx_ring.size);
  nic->rx = nic->rx_ring.virt;
  nic->tx = nic->tx_ring.virt;
  nic->rx_next = nic->tx_next = nic->tx_clean = nic->tx_pending = 0;
  nic->rx_discard = false;
  for(unsigned i = 0; i < E1000_RING_SIZE; i++) {
    nic->rx[i].address = nic->rx_buffers.phys + i * E1000_BUFFER_SIZE;
    nic->tx[i].address = nic->tx_buffers.phys + i * E1000_BUFFER_SIZE;
  }
  // x86 coherent DMA: release descriptor stores before publishing tails/MMIO.
  __atomic_thread_fence(__ATOMIC_RELEASE);
  e1000_write(nic, E1000_RDBAL, (uint32_t)nic->rx_ring.phys);
  e1000_write(nic, E1000_RDBAH, (uint32_t)(nic->rx_ring.phys >> 32));
  e1000_write(nic, E1000_RDLEN, E1000_RING_SIZE * sizeof(e1000_rx_desc_t));
  e1000_write(nic, E1000_RDH, 0);
  e1000_write(nic, E1000_RDT, E1000_RING_SIZE - 1);
  e1000_write(nic, E1000_TDBAL, (uint32_t)nic->tx_ring.phys);
  e1000_write(nic, E1000_TDBAH, (uint32_t)(nic->tx_ring.phys >> 32));
  e1000_write(nic, E1000_TDLEN, E1000_RING_SIZE * sizeof(e1000_tx_desc_t));
  e1000_write(nic, E1000_TDH, 0);
  e1000_write(nic, E1000_TDT, 0);
  e1000_write(nic, E1000_RDTR, 0);
  e1000_write(nic, E1000_RADV, 0);
  e1000_write(nic, E1000_TIDV, 0);
  e1000_write(nic, E1000_TADV, 0);
  e1000_write(nic, E1000_ITR, 4000);  // At most ~977 interrupts/second.
  for(unsigned i = 0; i < 128; i++) {
    e1000_write(nic, E1000_MTA + i * 4, 0);
  }
  for(unsigned i = 1; i < 16; i++) {
    e1000_write(nic, E1000_RAH + i * 8, 0);
  }
  e1000_write_mac(nic, nic->net.mac);
  e1000_write(nic, E1000_CTRL, e1000_read(nic, E1000_CTRL) | E1000_CTRL_SLU | E1000_CTRL_ASDE);
  e1000_write(nic, E1000_TIPG, 10 | (8 << 10) | (6 << 20));
  e1000_write(nic, E1000_TCTL, E1000_TCTL_EN | E1000_TCTL_PSP | (15 << 4) | (64 << 12));
  // 2048-byte receive buffers, unicast to RAR0 and broadcast; no promiscuous mode.
  e1000_write(nic, E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SECRC);
  nic->net.link_up = (e1000_read(nic, E1000_STATUS) & E1000_STATUS_LU) != 0;
  nic->net.running = true;
  e1000_flush(nic);
}

static void e1000_reap_tx(e1000_t* nic) {
  bool full = nic->tx_pending == E1000_RING_SIZE - 1;
  while(nic->tx_pending != 0) {
    volatile e1000_tx_desc_t* desc = &nic->tx[nic->tx_clean];
    uint8_t status = desc->status;
    if(!(status & E1000_TX_DD)) {
      break;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if(status & 0x06) {  // Excess collisions or late collision.
      nic->net.stats.tx_errors++;
    } else {
      nic->net.stats.tx_packets++;
      nic->net.stats.tx_bytes += desc->length;
    }
    nic->tx_clean = (nic->tx_clean + 1) % E1000_RING_SIZE;
    nic->tx_pending--;
  }
  if(full && nic->tx_pending < E1000_RING_SIZE - 1) {
    poll_device_notify(nic->net.raw_files, POLLOUT);
  }
}

static int e1000_transmit(netdev_t* dev, const void* frame, size_t length) {
  e1000_t* nic = dev->driver;
  e1000_reap_tx(nic);
  if(nic->tx_pending && ns_from_boot() - nic->tx_started[nic->tx_clean] > E1000_TX_TIMEOUT_NS) {
    // Retain DMA storage until an explicit reset has stopped the device.
    return -ETIMEDOUT;
  }
  // Keep one descriptor unused: equal hardware head/tail means empty, not full.
  if(nic->tx_pending == E1000_RING_SIZE - 1) {
    dev->stats.tx_busy++;
    return -EAGAIN;
  }
  unsigned index = nic->tx_next;
  uint8_t* buffer = (uint8_t*)nic->tx_buffers.virt + index * E1000_BUFFER_SIZE;
  memcpy(buffer, frame, length);
  if(length < 60) {
    memset(buffer + length, 0, 60 - length);
    length = 60;
  }
  volatile e1000_tx_desc_t* desc = &nic->tx[index];
  desc->length = (uint16_t)length;
  desc->cso = desc->css = 0;
  desc->special = 0;
  desc->status = 0;
  desc->command = E1000_TX_EOP | E1000_TX_IFCS | E1000_TX_RS;
  nic->tx_started[index] = ns_from_boot();
  nic->tx_next = (index + 1) % E1000_RING_SIZE;
  nic->tx_pending++;
  __atomic_thread_fence(__ATOMIC_RELEASE);
  e1000_write(nic, E1000_TDT, nic->tx_next);
  e1000_flush(nic);
  return 0;
}

static bool e1000_interrupt(void* ctx) {
  e1000_t* nic = ctx;
  uint64_t flags = netdev_lock(&nic->net);
  uint32_t cause = e1000_read(nic, E1000_ICR);  // Read-to-clear; dispatcher sends EOI.
  if(!(cause & E1000_IRQ_MASK)) {
    netdev_unlock(&nic->net, flags);
    return false;
  }
  nic->net.stats.interrupts++;
  if(!nic->net.running) {
    netdev_unlock(&nic->net, flags);
    return true;
  }
  if(cause & E1000_ICR_LSC) {
    nic->net.link_up = (e1000_read(nic, E1000_STATUS) & E1000_STATUS_LU) != 0;
    nic->net.stats.link_changes++;
    poll_device_notify(nic->net.raw_files, nic->net.link_up ? POLLOUT : POLLERR);
  }
  if(cause & E1000_ICR_RXO) {
    nic->net.stats.rx_overruns++;
  }
  e1000_reap_tx(nic);
  // Bound IRQ work to a single ring. New completions retrigger the device IRQ.
  for(unsigned processed = 0; processed < E1000_RING_SIZE; processed++) {
    unsigned index = nic->rx_next;
    volatile e1000_rx_desc_t* desc = &nic->rx[index];
    uint8_t status = desc->status;
    if(!(status & E1000_RX_DD)) {
      break;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    bool end = (status & E1000_RX_EOP) != 0;
    if(nic->rx_discard || !end || desc->errors || desc->length < 14 || desc->length > NETDEV_FRAME_MAX) {
      nic->net.stats.rx_errors++;
      nic->rx_discard = !end;
    } else {
      netdev_rx_enqueue_locked(&nic->net, (uint8_t*)nic->rx_buffers.virt + index * E1000_BUFFER_SIZE,
                                desc->length);
    }
    desc->status = 0;
    desc->errors = 0;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    e1000_write(nic, E1000_RDT, index);
    nic->rx_next = (index + 1) % E1000_RING_SIZE;
  }
  e1000_flush(nic);
  netdev_unlock(&nic->net, flags);
  return true;
}

static int e1000_set_mac(netdev_t* dev, const uint8_t mac[6]) {
  e1000_t* nic = dev->driver;
  if(!dev->running) {
    return -ENETDOWN;
  }
  uint32_t control = e1000_read(nic, E1000_RCTL);
  e1000_write(nic, E1000_RCTL, control & ~E1000_RCTL_EN);
  e1000_flush(nic);
  e1000_write_mac(nic, mac);
  e1000_write(nic, E1000_RCTL, control);
  e1000_flush(nic);
  return 0;
}

static int e1000_reset(netdev_t* dev) {
  e1000_t* nic = dev->driver;
  e1000_reap_tx(nic);
  dev->running = dev->link_up = false;
  int result = e1000_hw_reset(nic);
  if(result != 0) {
    // Never free or reuse rings while hardware ownership is uncertain.
    return result;
  }
  dev->stats.tx_dropped += nic->tx_pending;
  dev->stats.rx_dropped += dev->rx_count;
  dev->rx_head = dev->rx_count = 0;
  e1000_configure_rings(nic);
  dev->stats.resets++;
  e1000_write(nic, E1000_IMS, E1000_IRQ_MASK);
  e1000_flush(nic);
  return 0;
}

static short e1000_tx_poll(netdev_t* dev) {
  e1000_t* nic = dev->driver;
  e1000_reap_tx(nic);
  if(nic->tx_pending && ns_from_boot() - nic->tx_started[nic->tx_clean] > E1000_TX_TIMEOUT_NS) {
    return POLLERR;
  }
  return nic->tx_pending < E1000_RING_SIZE - 1 ? POLLOUT : 0;
}

static const netdev_ops_t e1000_ops = {
  .tx_poll = e1000_tx_poll,
  .transmit = e1000_transmit,
  .set_mac = e1000_set_mac,
  .reset = e1000_reset,
};

bool e1000_supported(uint32_t vendor_device) {
  return vendor_device == E1000_PCI_ID;
}

static void e1000_free_dma(e1000_t* nic) {
  dma_buffer_free(&nic->tx_buffers);
  dma_buffer_free(&nic->rx_buffers);
  dma_buffer_free(&nic->tx_ring);
  dma_buffer_free(&nic->rx_ring);
}

int e1000_pci_probe(const pci_device_location_t* location, uint32_t vendor_device) {
  if(location == NULL || !e1000_supported(vendor_device)) {
    return -ENODEV;
  }
  for(size_t i = 0; i < controller_count; i++) {
    pci_device_location_t* p = &controllers[i].pci;
    if(p->segment == location->segment && p->bus == location->bus &&
       p->device == location->device && p->function == location->function) {
      return -EEXIST;
    }
  }
  if(controller_count == NETDEV_MAX_DEVICES || netdev_count() == NETDEV_MAX_DEVICES) {
    return -ENOSPC;
  }
  e1000_t* nic = &controllers[controller_count];
  memset(nic, 0, sizeof(*nic));
  nic->pci = *location;
  nic->net.driver = nic;
  nic->net.ops = &e1000_ops;
  spinlock_init(&nic->net.lock);
  uint32_t command = e1000_pci_read(nic, PCI_CONFIG_STATUS_COMMAND) & 0xffff;
  uint32_t bar = e1000_pci_read(nic, PCI_CONFIG_BAR0);
  uint32_t irq = e1000_pci_read(nic, PCI_CONFIG_INTERRUPT_LINE);
  // This supported PCI model has a 32-bit memory BAR. Reject I/O and 64-bit BARs.
  if((bar & 7) != 0 || !(bar & ~0x0fu) || (irq & 0xff) == 0xff ||
     (irq & 0xff) == 0 || ((irq >> 8) & 0xff) == 0) {
    return -ENODEV;
  }
  // Disable decoding/bus mastering while sizing BAR0; don't echo W1C PCI status bits.
  e1000_pci_write(nic, PCI_CONFIG_STATUS_COMMAND, command & ~7u);
  e1000_pci_write(nic, PCI_CONFIG_BAR0, 0xffffffff);
  uint32_t mask = e1000_pci_read(nic, PCI_CONFIG_BAR0) & ~0x0fu;
  e1000_pci_write(nic, PCI_CONFIG_BAR0, bar);
  uint32_t size = ~mask + 1;
  uint32_t base = bar & ~0x0fu;
  int result = -ENODEV;
  if(size < E1000_MMIO_SIZE || (size & (size - 1)) || (base & (size - 1))) {
    goto restore_command;
  }
  // Use the existing Limine HHDM mapping, as the PCI/AHCI drivers do. Verify its coverage.
  uintptr_t address = physical_to_virtual(base);
  if(virtual_to_physical(address) != base ||
     virtual_to_physical(address + E1000_MMIO_SIZE - 1) != (phys_addr_t)base + E1000_MMIO_SIZE - 1) {
    result = -EFAULT;
    goto restore_command;
  }
  nic->regs = (volatile uint32_t*)address;
  e1000_pci_write(nic, PCI_CONFIG_STATUS_COMMAND, (command | PCI_COMMAND_MEMORY_SPACE) &
                    ~(PCI_COMMAND_BUS_MASTER | PCI_COMMAND_INTX_DISABLE));
  result = e1000_hw_reset(nic);
  if(result != 0) {
    goto restore_command;
  }
  uint32_t low = e1000_read(nic, E1000_RAL);
  uint32_t high = e1000_read(nic, E1000_RAH);
  for(unsigned i = 0; i < 4; i++) {
    nic->net.mac[i] = (uint8_t)(low >> (i * 8));
  }
  nic->net.mac[4] = (uint8_t)high;
  nic->net.mac[5] = (uint8_t)(high >> 8);
  if(!netdev_valid_mac(nic->net.mac)) {
    result = -EINVAL;
    goto restore_command;
  }
  if(!dma_alloc_default(&nic->rx_ring, E1000_RING_SIZE * sizeof(e1000_rx_desc_t)) ||
     !dma_alloc_default(&nic->tx_ring, E1000_RING_SIZE * sizeof(e1000_tx_desc_t)) ||
     !dma_alloc_default(&nic->rx_buffers, E1000_RING_SIZE * E1000_BUFFER_SIZE) ||
     !dma_alloc_default(&nic->tx_buffers, E1000_RING_SIZE * E1000_BUFFER_SIZE)) {
    result = -ENOMEM;
    goto free_dma;
  }
  irq_config_t config = {.level_triggered = true, .active_low = true};
  result = irq_register(irq & 0xff, e1000_interrupt, nic, &config, &nic->irq_handle);
  if(result != 0) {
    goto free_dma;
  }
  result = netdev_register(&nic->net);
  if(result != 0) {
    irq_unregister(nic->irq_handle);
    goto free_dma;
  }
  e1000_pci_write(nic, PCI_CONFIG_STATUS_COMMAND, (command | PCI_COMMAND_MEMORY_SPACE |
                    PCI_COMMAND_BUS_MASTER) & ~PCI_COMMAND_INTX_DISABLE);
  e1000_configure_rings(nic);
  controller_count++;
  e1000_write(nic, E1000_IMS, E1000_IRQ_MASK);
  e1000_flush(nic);
  serial_printf("net: %s e1000 (82540EM) PCI %04x:%02x:%02x.%u IRQ %u MAC %02x:%02x:%02x:%02x:%02x:%02x link=%s\n",
                nic->net.name, location->segment, location->bus, location->device, location->function,
                irq & 0xff, nic->net.mac[0], nic->net.mac[1], nic->net.mac[2],
                nic->net.mac[3], nic->net.mac[4], nic->net.mac[5], nic->net.link_up ? "up" : "down");
  return 0;

free_dma:
  // RX/TX have not been enabled and bus mastering is still disabled here.
  e1000_free_dma(nic);
restore_command:
  e1000_pci_write(nic, PCI_CONFIG_STATUS_COMMAND, command);
  return result;
}
