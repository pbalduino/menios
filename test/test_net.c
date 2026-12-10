#include <unity.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "../src/kernel/drivers/net/netdev.c"
#include "../src/kernel/drivers/net/e1000.c"

static int device_error;
static unsigned writable_wakes;
void poll_file_notify(file_t* file, short events) {
  if(events & POLLOUT) { ++writable_wakes; }
}
int char_device_register(char_device_t* device) {
  device->dev = 0x100;
  return device_error;
}
file_t* file_create(const file_ops_t* ops, void* data, uint32_t mode) {
  file_t* file = malloc(sizeof(*file));
  if(file) { *file = (file_t){.ops = ops, .private_data = data, .mode = mode, .refcount = 1}; }
  return file;
}

static uint32_t registers[E1000_MMIO_SIZE / 4];
static uint32_t pci_bar, pci_command, pci_irq;
static unsigned pci_writes, allocations, releases, fail_allocation;
static bool reset_completes, mapping_present, irq_enabled;
static uint64_t clock_ns;
static int register_error;
static irq_handler_fn installed_handler;
static void* installed_context;
static unsigned irq_registrations, irq_removals;
static const pci_device_location_t location = {.segment = 0, .bus = 0, .device = 2, .function = 0};

uint64_t interrupts_save_disable(void) {
  bool saved = irq_enabled;
  irq_enabled = false;
  return saved;
}
void interrupts_restore(uint64_t flags) { irq_enabled = flags != 0; }

useconds_t ns_from_boot(void) {
  clock_ns += 1000000;
  if(reset_completes) {
    registers[E1000_CTRL / 4] &= ~E1000_CTRL_RST;
  }
  return clock_ns;
}

uint32_t pci_config_read_segment(uint16_t segment, uint8_t bus, uint8_t device, uint8_t function, uint16_t reg) {
  TEST_ASSERT_EQUAL_UINT(location.segment, segment);
  TEST_ASSERT_EQUAL_UINT(location.bus, bus);
  TEST_ASSERT_EQUAL_UINT(location.device, device);
  TEST_ASSERT_EQUAL_UINT(location.function, function);
  switch(reg) {
    case PCI_CONFIG_BAR0: return pci_bar == 0xffffffff ? 0xfffe0000 : pci_bar;
    case PCI_CONFIG_STATUS_COMMAND: return pci_command | 0xffff0000;
    case PCI_CONFIG_INTERRUPT_LINE: return pci_irq;
    default: return 0;
  }
}
void pci_config_write_segment(uint16_t segment, uint8_t bus, uint8_t device, uint8_t function,
                              uint16_t reg, uint32_t value) {
  (void)segment; (void)bus; (void)device; (void)function;
  pci_writes++;
  if(reg == PCI_CONFIG_BAR0) {
    TEST_ASSERT_BITS_LOW(7, pci_command);
    pci_bar = value;
  } else if(reg == PCI_CONFIG_STATUS_COMMAND) {
    TEST_ASSERT_EQUAL_HEX32(0, value & 0xffff0000);  // Do not clear W1C status bits.
    pci_command = value;
  }
}
virt_addr_t physical_to_virtual(phys_addr_t address) {
  return (virt_addr_t)registers + (address - 0x10000000);
}
phys_addr_t virtual_to_physical(virt_addr_t address) {
  return mapping_present ? 0x10000000 + address - (virt_addr_t)registers : PHYS_ADDR_INVALID;
}
bool dma_buffer_alloc(dma_buffer_t* buffer, size_t size, size_t alignment, phys_addr_t max, bool zero) {
  TEST_ASSERT_EQUAL_UINT(4096, alignment);
  TEST_ASSERT_EQUAL_HEX64(0xffffffff, max);
  if(++allocations == fail_allocation) {
    return false;
  }
  buffer->virt = malloc(size);
  TEST_ASSERT_NOT_NULL(buffer->virt);
  buffer->size = size;
  buffer->page_count = (size + 4095) / 4096;
  buffer->phys = 0x20000000 + allocations * 0x100000;
  if(zero) {
    memset(buffer->virt, 0, size);
  }
  return true;
}
void dma_buffer_free(dma_buffer_t* buffer) {
  if(buffer->virt) {
    TEST_ASSERT_BITS_LOW(PCI_COMMAND_BUS_MASTER, pci_command);
    releases++;
    free(buffer->virt);
    memset(buffer, 0, sizeof(*buffer));
  }
}
int irq_register(uint32_t irq, irq_handler_fn handler, void* ctx,
                  const irq_config_t* config, struct irq_handle** handle) {
  TEST_ASSERT_EQUAL_UINT(11, irq);
  TEST_ASSERT_TRUE(config->level_triggered);
  TEST_ASSERT_TRUE(config->active_low);
  TEST_ASSERT_BITS_LOW(E1000_RCTL_EN, registers[E1000_RCTL / 4]);
  TEST_ASSERT_BITS_LOW(PCI_COMMAND_BUS_MASTER, pci_command);
  if(register_error) {
    return register_error;
  }
  installed_handler = handler;
  installed_context = ctx;
  irq_registrations++;
  *handle = (struct irq_handle*)1;
  return 0;
}
int irq_unregister(struct irq_handle* handle) {
  (void)handle;
  irq_removals++;
  return 0;
}

void setUp(void) {
  memset(registers, 0, sizeof(registers));
  memset(controllers, 0, sizeof(controllers));
  memset(devices, 0, sizeof(devices));
  controller_count = device_count = 0;
  pci_bar = 0x10000000;
  pci_command = 0;
  pci_irq = 0x010b;
  pci_writes = allocations = releases = fail_allocation = 0;
  register_error = 0;
  device_error = 0;
  irq_registrations = irq_removals = 0;
  installed_handler = NULL;
  installed_context = NULL;
  reset_completes = mapping_present = irq_enabled = true;
  clock_ns = 0;
  registers[E1000_RAL / 4] = 0x12005452;
  registers[E1000_RAH / 4] = 0x80005634;
  registers[E1000_STATUS / 4] = E1000_STATUS_LU;
}
void tearDown(void) {
  pci_command = 0;
  for(unsigned i = 0; i < NETDEV_MAX_DEVICES; i++) {
    e1000_free_dma(&controllers[i]);
  }
}
static e1000_t* probe(void) {
  TEST_ASSERT_EQUAL_INT(0, e1000_pci_probe(&location, E1000_PCI_ID));
  return &controllers[0];
}
static bool interrupt(uint32_t cause) {
  registers[E1000_ICR / 4] = cause;
  bool handled = installed_handler(installed_context);
  registers[E1000_ICR / 4] = 0;  // Emulate read-to-clear ICR.
  return handled;
}
static void rx_packet(e1000_t* nic, size_t length, uint8_t status, uint8_t errors, uint8_t value) {
  unsigned index = nic->rx_next;
  memset((uint8_t*)nic->rx_buffers.virt + index * E1000_BUFFER_SIZE, value, E1000_BUFFER_SIZE);
  nic->rx[index].length = length;
  nic->rx[index].status = status;
  nic->rx[index].errors = errors;
  TEST_ASSERT_TRUE(interrupt(E1000_ICR_RXT0));
}

static void test_probe_detects_only_supported_model(void) {
  TEST_ASSERT_FALSE(e1000_supported(0x10d38086));
  TEST_ASSERT_EQUAL_INT(-ENODEV, e1000_pci_probe(&location, 0x10d38086));
  TEST_ASSERT_EQUAL_UINT(0, pci_writes);
  TEST_ASSERT_EQUAL_UINT(0, netdev_count());
  TEST_ASSERT_EQUAL_UINT(0, allocations);
}
static void test_probe_initializes_mac_dma_irq_and_interface(void) {
  e1000_t* nic = probe();
  const uint8_t mac[] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
  TEST_ASSERT_EQUAL_MEMORY(mac, nic->net.mac, 6);
  TEST_ASSERT_EQUAL_STRING("eth0", netdev_get(0)->name);
  TEST_ASSERT_NULL(netdev_get(1));
  TEST_ASSERT_TRUE(nic->net.link_up);
  TEST_ASSERT_TRUE(nic->net.running);
  TEST_ASSERT_BITS_HIGH(PCI_COMMAND_BUS_MASTER | PCI_COMMAND_MEMORY_SPACE, pci_command);
  TEST_ASSERT_EQUAL_UINT(1, irq_registrations);
  TEST_ASSERT_EQUAL_UINT(4, allocations);
  TEST_ASSERT_EQUAL_UINT(512, registers[E1000_RDLEN / 4]);
  TEST_ASSERT_EQUAL_UINT(512, registers[E1000_TDLEN / 4]);
  TEST_ASSERT_EQUAL_UINT(31, registers[E1000_RDT / 4]);
  TEST_ASSERT_EQUAL_HEX64(nic->rx_buffers.phys + 31 * 2048, nic->rx[31].address);
  TEST_ASSERT_EQUAL_HEX32(E1000_IRQ_MASK, registers[E1000_IMS / 4]);
}
static void test_bad_bar_and_irq_are_rejected_before_dma(void) {
  const uint32_t bars[] = {0, 0x10000001, 0x10000004, 0x10001000};
  for(unsigned i = 0; i < sizeof(bars) / sizeof(bars[0]); i++) {
    pci_bar = bars[i];
    TEST_ASSERT_EQUAL_INT(-ENODEV, e1000_pci_probe(&location, E1000_PCI_ID));
    TEST_ASSERT_EQUAL_UINT(0, allocations);
    TEST_ASSERT_EQUAL_UINT(0, pci_command);
  }
  pci_bar = 0x10000000;
  const uint32_t irqs[] = {0x01ff, 0x0100, 0x000b};
  for(unsigned i = 0; i < sizeof(irqs) / sizeof(irqs[0]); i++) {
    pci_irq = irqs[i];
    TEST_ASSERT_EQUAL_INT(-ENODEV, e1000_pci_probe(&location, E1000_PCI_ID));
  }
}
static void test_missing_mmio_mapping_fails_without_access(void) {
  mapping_present = false;
  TEST_ASSERT_EQUAL_INT(-EFAULT, e1000_pci_probe(&location, E1000_PCI_ID));
  TEST_ASSERT_EQUAL_UINT(0, allocations);
  TEST_ASSERT_EQUAL_UINT(0, pci_command);
}
static void test_reset_timeout_is_bounded_and_does_not_allocate(void) {
  reset_completes = false;
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, e1000_pci_probe(&location, E1000_PCI_ID));
  TEST_ASSERT_EQUAL_UINT(0, allocations);
  TEST_ASSERT_EQUAL_UINT(0, netdev_count());
  TEST_ASSERT_EQUAL_UINT(0, pci_command);
}
static void test_invalid_mac_does_not_publish_device(void) {
  registers[E1000_RAL / 4] = registers[E1000_RAH / 4] = 0;
  TEST_ASSERT_EQUAL_INT(-EINVAL, e1000_pci_probe(&location, E1000_PCI_ID));
  TEST_ASSERT_EQUAL_UINT(0, allocations);
  TEST_ASSERT_EQUAL_UINT(0, netdev_count());
}
static void test_every_dma_allocation_failure_unwinds(void) {
  for(unsigned fail = 1; fail <= 4; fail++) {
    fail_allocation = fail;
    allocations = releases = 0;
    TEST_ASSERT_EQUAL_INT(-ENOMEM, e1000_pci_probe(&location, E1000_PCI_ID));
    TEST_ASSERT_EQUAL_UINT(fail - 1, releases);
    TEST_ASSERT_EQUAL_UINT(0, netdev_count());
    TEST_ASSERT_EQUAL_UINT(0, pci_command);
    TEST_ASSERT_EQUAL_UINT(0, irq_registrations);
  }
}
static void test_irq_registration_failure_unwinds_dma(void) {
  register_error = -EIO;
  TEST_ASSERT_EQUAL_INT(-EIO, e1000_pci_probe(&location, E1000_PCI_ID));
  TEST_ASSERT_EQUAL_UINT(4, releases);
  TEST_ASSERT_EQUAL_UINT(0, pci_command);
  TEST_ASSERT_EQUAL_UINT(0, netdev_count());
}
static void test_duplicate_probe_does_not_reset_live_device(void) {
  probe();
  unsigned writes = pci_writes;
  TEST_ASSERT_EQUAL_INT(-EEXIST, e1000_pci_probe(&location, E1000_PCI_ID));
  TEST_ASSERT_EQUAL_UINT(writes, pci_writes);
  TEST_ASSERT_EQUAL_UINT(4, allocations);
  TEST_ASSERT_EQUAL_UINT(1, netdev_count());
}
static void test_tx_copies_pads_and_preserves_irq_state(void) {
  e1000_t* nic = probe();
  uint8_t frame[14];
  memset(frame, 0xa5, sizeof(frame));
  for(unsigned i = 0; i < 2; i++) {
    irq_enabled = i != 0;
    TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
    TEST_ASSERT_EQUAL_INT(i != 0, irq_enabled);
  }
  memset(frame, 0, sizeof(frame));
  uint8_t* stored = nic->tx_buffers.virt;
  for(unsigned i = 0; i < 14; i++) {
    TEST_ASSERT_EQUAL_HEX8(0xa5, stored[i]);
  }
  for(unsigned i = 14; i < 60; i++) {
    TEST_ASSERT_EQUAL_HEX8(0, stored[i]);
  }
  TEST_ASSERT_EQUAL_UINT(60, nic->tx[0].length);
  TEST_ASSERT_EQUAL_HEX8(E1000_TX_EOP | E1000_TX_IFCS | E1000_TX_RS, nic->tx[0].command);
  TEST_ASSERT_EQUAL_UINT(0, nic->net.stats.tx_packets);
  TEST_ASSERT_EQUAL_UINT(2, registers[E1000_TDT / 4]);
}
static void test_tx_backpressure_completion_and_wraparound(void) {
  e1000_t* nic = probe();
  file_t* raw;
  TEST_ASSERT_EQUAL_INT(0, netdev_device_open(&nic->net.device, O_RDWR, &raw));
  writable_wakes = 0;
  uint8_t frame[60] = {0};
  for(unsigned round = 0; round < 4; round++) {
    for(unsigned i = 0; i < 31; i++) {
      TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
    }
    unsigned tail = registers[E1000_TDT / 4];
    TEST_ASSERT_EQUAL_INT(0, raw->ops->poll(raw));
    TEST_ASSERT_EQUAL_INT(-EAGAIN, netdev_transmit(&nic->net, frame, sizeof(frame)));
    TEST_ASSERT_EQUAL_UINT(tail, registers[E1000_TDT / 4]);
    for(unsigned i = 0; i < 32; i++) {
      nic->tx[i].status = E1000_TX_DD;
    }
    TEST_ASSERT_TRUE(interrupt(E1000_ICR_TXDW));
    TEST_ASSERT_EQUAL_UINT(0, nic->tx_pending);
    TEST_ASSERT_EQUAL_INT(POLLOUT, raw->ops->poll(raw));
    TEST_ASSERT_EQUAL_UINT(round + 1, writable_wakes);
  }
  raw->ops->close(raw);
  free(raw);
  TEST_ASSERT_EQUAL_UINT(124, nic->net.stats.tx_packets);
  TEST_ASSERT_EQUAL_UINT(124 * 60, nic->net.stats.tx_bytes);
  TEST_ASSERT_EQUAL_UINT(4, nic->net.stats.tx_busy);
  TEST_ASSERT_EQUAL_UINT(4, allocations);  // Nothing allocates in TX/IRQ.
}
static void test_tx_errors_and_timeout_recovery(void) {
  e1000_t* nic = probe();
  uint8_t frame[60] = {0};
  TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
  nic->tx[0].status = E1000_TX_DD | 2;
  interrupt(E1000_ICR_TXDW);
  TEST_ASSERT_EQUAL_UINT(1, nic->net.stats.tx_errors);
  TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
  clock_ns += E1000_TX_TIMEOUT_NS;
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, netdev_transmit(&nic->net, frame, sizeof(frame)));
  TEST_ASSERT_EQUAL_UINT(0, releases);
  TEST_ASSERT_EQUAL_INT(0, netdev_reset(&nic->net));
  TEST_ASSERT_EQUAL_UINT(1, nic->net.stats.tx_dropped);
  TEST_ASSERT_EQUAL_UINT(1, nic->net.stats.resets);
  TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
}
static void test_rx_copies_before_recycling_and_wraps(void) {
  e1000_t* nic = probe();
  uint8_t frame[NETDEV_FRAME_MAX];
  for(unsigned i = 0; i < 100; i++) {
    unsigned index = nic->rx_next;
    rx_packet(nic, sizeof(frame), E1000_RX_DD | E1000_RX_EOP, 0, (uint8_t)i);
    memset(nic->rx_buffers.virt, 0xff, nic->rx_buffers.size);
    size_t length;
    TEST_ASSERT_EQUAL_INT(0, netdev_receive(&nic->net, frame, sizeof(frame), &length));
    TEST_ASSERT_EQUAL_UINT(sizeof(frame), length);
    TEST_ASSERT_EQUAL_UINT(i, frame[0]);
    TEST_ASSERT_EQUAL_UINT(i, frame[sizeof(frame) - 1]);
    TEST_ASSERT_EQUAL_UINT(index, registers[E1000_RDT / 4]);
    TEST_ASSERT_EQUAL_UINT(0, nic->rx[index].status);
  }
  TEST_ASSERT_EQUAL_UINT(100, nic->net.stats.rx_packets);
  TEST_ASSERT_EQUAL_UINT(4, allocations);
}
static void test_rx_queue_full_drops_without_overwriting_or_stalling_ring(void) {
  e1000_t* nic = probe();
  for(unsigned i = 0; i < 40; i++) {
    rx_packet(nic, 60, 3, 0, (uint8_t)i);
  }
  TEST_ASSERT_EQUAL_UINT(8, nic->net.stats.rx_dropped);
  TEST_ASSERT_EQUAL_UINT(40, nic->net.stats.rx_packets);
  for(unsigned i = 0; i < 32; i++) {
    uint8_t frame[60];
    size_t length;
    TEST_ASSERT_EQUAL_INT(0, netdev_receive(&nic->net, frame, sizeof(frame), &length));
    TEST_ASSERT_EQUAL_UINT(i, frame[0]);
  }
  rx_packet(nic, 60, 3, 0, 0x55);
  TEST_ASSERT_EQUAL_UINT(1, nic->net.rx_count);
}
static void test_rx_rejects_errors_oversize_and_fragmented_frames(void) {
  e1000_t* nic = probe();
  rx_packet(nic, 60, 3, 1, 0);
  rx_packet(nic, NETDEV_FRAME_MAX + 1, 3, 0, 0);
  rx_packet(nic, 13, 3, 0, 0);
  rx_packet(nic, 100, E1000_RX_DD, 0, 0);
  rx_packet(nic, 60, 3, 0, 0);  // Final fragment must also be discarded.
  TEST_ASSERT_EQUAL_UINT(0, nic->net.rx_count);
  TEST_ASSERT_EQUAL_UINT(5, nic->net.stats.rx_errors);
  rx_packet(nic, 60, 3, 0, 1);
  TEST_ASSERT_EQUAL_UINT(1, nic->net.rx_count);
}
static void test_short_receive_buffer_keeps_packet(void) {
  e1000_t* nic = probe();
  rx_packet(nic, 60, 3, 0, 0x12);
  uint8_t frame[60];
  size_t length = 999;
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, netdev_receive(&nic->net, frame, 10, &length));
  TEST_ASSERT_EQUAL_UINT(60, length);
  TEST_ASSERT_EQUAL_UINT(1, nic->net.rx_count);
  TEST_ASSERT_EQUAL_INT(0, netdev_receive(&nic->net, frame, sizeof(frame), &length));
  TEST_ASSERT_EQUAL_HEX8(0x12, frame[59]);
  TEST_ASSERT_EQUAL_INT(-EAGAIN, netdev_receive(&nic->net, frame, sizeof(frame), &length));
  TEST_ASSERT_EQUAL_UINT(0, length);
}
static void test_link_interrupts_shared_irq_and_overrun(void) {
  e1000_t* nic = probe();
  TEST_ASSERT_FALSE(interrupt(0));
  TEST_ASSERT_EQUAL_UINT(0, nic->net.stats.interrupts);
  registers[E1000_STATUS / 4] = 0;
  TEST_ASSERT_TRUE(interrupt(E1000_ICR_LSC | E1000_ICR_RXO));
  uint8_t frame[60] = {0};
  TEST_ASSERT_EQUAL_INT(-ENETDOWN, netdev_transmit(&nic->net, frame, sizeof(frame)));
  TEST_ASSERT_EQUAL_UINT(0, nic->tx_pending);
  TEST_ASSERT_EQUAL_UINT(1, nic->net.stats.rx_overruns);
  registers[E1000_STATUS / 4] = E1000_STATUS_LU;
  interrupt(E1000_ICR_LSC);
  TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
  TEST_ASSERT_EQUAL_UINT(2, nic->net.stats.link_changes);
}
static void test_mac_validation_and_reset_preserves_address(void) {
  e1000_t* nic = probe();
  uint8_t mac[6] = {0};
  TEST_ASSERT_EQUAL_INT(-EINVAL, netdev_set_mac(&nic->net, mac));
  mac[0] = 1;
  TEST_ASSERT_EQUAL_INT(-EINVAL, netdev_set_mac(&nic->net, mac));
  mac[0] = 2; mac[5] = 0xab;
  TEST_ASSERT_EQUAL_INT(0, netdev_set_mac(&nic->net, mac));
  TEST_ASSERT_EQUAL_INT(0, netdev_reset(&nic->net));
  TEST_ASSERT_EQUAL_MEMORY(mac, nic->net.mac, 6);
  TEST_ASSERT_EQUAL_HEX32(2, registers[E1000_RAL / 4]);
  TEST_ASSERT_EQUAL_HEX32(0x8000ab00, registers[E1000_RAH / 4]);
}
static void test_failed_runtime_reset_retains_dma_and_disables_io(void) {
  e1000_t* nic = probe();
  uint8_t frame[60] = {0};
  TEST_ASSERT_EQUAL_INT(0, netdev_transmit(&nic->net, frame, sizeof(frame)));
  reset_completes = false;
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, netdev_reset(&nic->net));
  TEST_ASSERT_FALSE(nic->net.running);
  TEST_ASSERT_EQUAL_UINT(0, releases);
  TEST_ASSERT_EQUAL_UINT(1, nic->tx_pending);
  TEST_ASSERT_EQUAL_INT(-ENETDOWN, netdev_transmit(&nic->net, frame, sizeof(frame)));
  reset_completes = true;
  TEST_ASSERT_EQUAL_INT(0, netdev_reset(&nic->net));
  TEST_ASSERT_EQUAL_UINT(1, nic->net.stats.tx_dropped);
  TEST_ASSERT_TRUE(nic->net.running);
}
static void test_invalid_transmit_sizes_do_not_publish_descriptors(void) {
  e1000_t* nic = probe();
  uint8_t frame[NETDEV_FRAME_MAX + 1] = {0};
  TEST_ASSERT_EQUAL_INT(-EINVAL, netdev_transmit(NULL, frame, 60));
  TEST_ASSERT_EQUAL_INT(-EINVAL, netdev_transmit(&nic->net, NULL, 60));
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, netdev_transmit(&nic->net, frame, 13));
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, netdev_transmit(&nic->net, frame, sizeof(frame)));
  TEST_ASSERT_EQUAL_UINT(0, nic->tx_pending);
  TEST_ASSERT_EQUAL_UINT(0, registers[E1000_TDT / 4]);
}

static void test_devfs_failure_unwinds_driver_registration(void) {
  device_error = -EEXIST;
  TEST_ASSERT_EQUAL_INT(-EEXIST, e1000_pci_probe(&location, E1000_PCI_ID));
  TEST_ASSERT_EQUAL_UINT(0, netdev_count());
  TEST_ASSERT_EQUAL_UINT(4, releases);
  TEST_ASSERT_EQUAL_UINT(1, irq_removals);
  device_error = 0;
  probe();
  TEST_ASSERT_EQUAL_STRING("eth0", netdev_get(0)->name);
}

static void test_packet_files_share_queue_and_respect_open_modes(void) {
  e1000_t* nic = probe();
  file_t *reader, *writer;
  TEST_ASSERT_EQUAL_INT(0, nic->net.device.open(&nic->net.device, O_RDONLY, &reader));
  TEST_ASSERT_EQUAL_INT(0, nic->net.device.open(&nic->net.device, O_WRONLY, &writer));
  TEST_ASSERT_EQUAL_UINT(FILE_MODE_READ, reader->mode);
  TEST_ASSERT_EQUAL_UINT(FILE_MODE_WRITE, writer->mode);
  struct stat st;
  reader->ops->stat(reader, &st);
  TEST_ASSERT_TRUE(S_ISCHR(st.st_mode));
  TEST_ASSERT_EQUAL_UINT(nic->net.device.dev, st.st_rdev);
  uint8_t data[1514] = {0};
  TEST_ASSERT_EQUAL_INT(-EAGAIN, reader->ops->read(reader, data, sizeof(data)));
  rx_packet(nic, 60, 3, 0, 42);
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE, reader->ops->read(reader, data, 59));
  TEST_ASSERT_EQUAL_INT(60, reader->ops->read(reader, data, sizeof(data)));
  TEST_ASSERT_EQUAL_INT(42, data[0]);
  TEST_ASSERT_EQUAL_INT(-EAGAIN, reader->ops->read(reader, data, sizeof(data)));
  TEST_ASSERT_EQUAL_INT(60, writer->ops->write(writer, data, 60));
  TEST_ASSERT_EQUAL_INT(0, writer->ops->write(writer, data, 0));
  free(reader); free(writer);
  TEST_ASSERT_TRUE(nic->net.running);
}

static void test_multiple_interfaces_and_capacity(void) {
  static netdev_t extra[NETDEV_MAX_DEVICES + 1];
  memset(extra, 0, sizeof(extra));
  for(unsigned i=0; i<NETDEV_MAX_DEVICES; i++) {
    extra[i].ops = &e1000_ops;
    extra[i].mac[0] = 2;
    TEST_ASSERT_EQUAL_INT(0, netdev_register(&extra[i]));
    TEST_ASSERT_EQUAL_CHAR('0'+i, extra[i].name[3]);
    TEST_ASSERT_EQUAL_PTR(&extra[i], netdev_get(i));
    TEST_ASSERT_EQUAL_INT(-EEXIST, netdev_register(&extra[i]));
  }
  extra[4].ops = &e1000_ops;
  extra[4].mac[0] = 2;
  TEST_ASSERT_EQUAL_INT(-ENOSPC, netdev_register(&extra[4]));
  TEST_ASSERT_EQUAL_UINT(NETDEV_MAX_DEVICES, netdev_count());
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_multiple_interfaces_and_capacity);
  RUN_TEST(test_devfs_failure_unwinds_driver_registration);
  RUN_TEST(test_packet_files_share_queue_and_respect_open_modes);
  RUN_TEST(test_probe_detects_only_supported_model);
  RUN_TEST(test_probe_initializes_mac_dma_irq_and_interface);
  RUN_TEST(test_bad_bar_and_irq_are_rejected_before_dma);
  RUN_TEST(test_missing_mmio_mapping_fails_without_access);
  RUN_TEST(test_reset_timeout_is_bounded_and_does_not_allocate);
  RUN_TEST(test_invalid_mac_does_not_publish_device);
  RUN_TEST(test_every_dma_allocation_failure_unwinds);
  RUN_TEST(test_irq_registration_failure_unwinds_dma);
  RUN_TEST(test_duplicate_probe_does_not_reset_live_device);
  RUN_TEST(test_tx_copies_pads_and_preserves_irq_state);
  RUN_TEST(test_tx_backpressure_completion_and_wraparound);
  RUN_TEST(test_tx_errors_and_timeout_recovery);
  RUN_TEST(test_rx_copies_before_recycling_and_wraps);
  RUN_TEST(test_rx_queue_full_drops_without_overwriting_or_stalling_ring);
  RUN_TEST(test_rx_rejects_errors_oversize_and_fragmented_frames);
  RUN_TEST(test_short_receive_buffer_keeps_packet);
  RUN_TEST(test_link_interrupts_shared_irq_and_overrun);
  RUN_TEST(test_mac_validation_and_reset_preserves_address);
  RUN_TEST(test_failed_runtime_reset_retains_dma_and_disables_io);
  RUN_TEST(test_invalid_transmit_sizes_do_not_publish_descriptors);
  return UNITY_END();
}
