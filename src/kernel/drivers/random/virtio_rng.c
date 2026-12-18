// Transitional VirtIO PCI entropy device, split queue 0, coherent x86 DMA.
#include <kernel/dma.h>
#include <kernel/ioport.h>
#include <kernel/kernel.h>
#include <kernel/pci.h>
#include <errno.h>
#include <kernel/random.h>
#include <kernel/serial.h>
#include <kernel/timer.h>
#include <kernel/tsc.h>
#include <kernel/workqueue.h>
#include <string.h>

enum {
  GUEST_FEATURES = 4, QUEUE_PFN = 8, QUEUE_SIZE = 12, QUEUE_SELECT = 14,
  QUEUE_NOTIFY = 16, DEVICE_STATUS = 18, ISR_STATUS = 19,
  ACK = 1, DRIVER = 2, DRIVER_OK = 4, FAILED = 128
};
struct descriptor { uint64_t address; uint32_t length; uint16_t flags, next; };
struct used_entry { uint32_t id, length; };
struct available_ring { uint16_t flags, index, entries[]; };
struct used_ring { uint16_t flags, index; struct used_entry entries[]; };

static dma_buffer_t memory;
static uint16_t port, slots, consumed;
static struct descriptor* descriptor;
static struct available_ring* available;
static struct used_ring* used;
static uint8_t* seed;
static size_t filled;
static bool pending, work_queued, failed;
static uint64_t next_request, seed_generation;

static void request_bytes(void) {
  if(filled == 0) { seed_generation = random_generation(); }
  descriptor->address = memory.phys + (seed - (uint8_t*)memory.virt) + filled;
  descriptor->length = RANDOM_SEED_BYTES - filled;
  descriptor->flags = 2; // VIRTQ_DESC_F_WRITE
  available->entries[consumed % slots] = 0;
  __atomic_store_n(&available->index, (uint16_t)(consumed + 1), __ATOMIC_RELEASE);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  pending = true;
  outw(port + QUEUE_NOTIFY, 0);
}

static void collect(void* unused) {
  (void)unused;
  uint64_t irq = interrupts_save_disable();
  uint16_t index = __atomic_load_n(&used->index, __ATOMIC_ACQUIRE);
  struct used_entry completion = used->entries[consumed % slots];
  if(index != (uint16_t)(consumed + 1) || completion.id != 0 || !completion.length ||
     completion.length > RANDOM_SEED_BYTES - filled) {
    // Keep DMA storage pinned even if a faulty device still references it.
    failed = true;
    outb(port + DEVICE_STATUS, ACK | DRIVER | DRIVER_OK | FAILED);
    serial_printf("random: invalid virtio-rng completion; source disabled\n");
  } else {
    consumed = index;
    filled += completion.length;
    pending = false;
    if(seed_generation != random_generation()) {
      // The completed DMA fragment and any previous fragments belong to the old VM.
      memset(seed, 0, RANDOM_SEED_BYTES);
      filled = 0;
      request_bytes();
    } else if(filled == RANDOM_SEED_BYTES) {
      random_seed(seed, seed_generation);
      memset(seed, 0, RANDOM_SEED_BYTES);
      filled = 0;
      next_request = ns_from_boot() + 60000000000ull;
    } else {
      request_bytes();
    }
  }
  work_queued = false;
  interrupts_restore(irq);
}

static void service_queue(void* unused) {
  (void)unused;
  if(failed || work_queued) { return; }
  if(!pending) {
    if(seed_generation != random_generation() || (uint64_t)ns_from_boot() >= next_request) { request_bytes(); }
    return;
  }
  if(__atomic_load_n(&used->index, __ATOMIC_ACQUIRE) == consumed) { return; }
  work_queued = true;
  if(workqueue_submit(WORKQUEUE_CLASS_GENERIC, collect, NULL)) { work_queued = false; }
}

int virtio_rng_probe(const pci_device_location_t* loc, uint32_t vendor_device) {
  if(vendor_device != 0x10051af4) { return -ENODEV; }
  if(port) { return -EBUSY; }
  uint32_t bar = pci_config_read_segment(loc->segment, loc->bus, loc->device, loc->function, PCI_CONFIG_BAR0);
  uint32_t base = bar & ~3u;
  if(!(bar & 1) || !base || base > UINT16_MAX - ISR_STATUS) { return -ENXIO; }
  ioport_region_t* region;
  if(ioport_reserve(base, ISR_STATUS + 1, &region)) { return -EBUSY; }
  uint32_t cmd = pci_config_read_segment(loc->segment, loc->bus, loc->device, loc->function, PCI_CONFIG_STATUS_COMMAND);
  pci_config_write_segment(loc->segment, loc->bus, loc->device, loc->function, PCI_CONFIG_STATUS_COMMAND,
                           (cmd & 0xffff) | 1 | PCI_COMMAND_BUS_MASTER | (1u << 10)); // Poll, disable INTx.
  outb(base + DEVICE_STATUS, 0);
  if(inb(base + DEVICE_STATUS) != 0) { goto fail; }
  outb(base + DEVICE_STATUS, ACK);
  outb(base + DEVICE_STATUS, ACK | DRIVER);
  outl(base + GUEST_FEATURES, 0);
  outw(base + QUEUE_SELECT, 0);
  slots = inw(base + QUEUE_SIZE);
  if(!slots || slots > 32768 || (slots & (slots - 1)) || inl(base + QUEUE_PFN)) { goto fail; }
  size_t avail_offset = slots * sizeof(*descriptor);
  size_t used_offset = (avail_offset + 6 + slots * sizeof(uint16_t) + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
  size_t seed_offset = used_offset + 6 + slots * sizeof(struct used_entry);
  if(!dma_alloc_default(&memory, seed_offset + RANDOM_SEED_BYTES)) { goto fail; }
  port = base;
  descriptor = memory.virt;
  available = (void*)((uint8_t*)memory.virt + avail_offset);
  used = (void*)((uint8_t*)memory.virt + used_offset);
  seed = (uint8_t*)memory.virt + seed_offset;
  available->flags = 1; // VIRTQ_AVAIL_F_NO_INTERRUPT
  outl(port + QUEUE_PFN, memory.phys / PAGE_SIZE);
  outb(port + DEVICE_STATUS, ACK | DRIVER | DRIVER_OK);
  request_bytes();
  register_timer_callback(service_queue);
  serial_printf("random: virtio-rng queue online\n");
  return 0;
fail:
  outb(base + DEVICE_STATUS, FAILED);
  pci_config_write_segment(loc->segment, loc->bus, loc->device, loc->function, PCI_CONFIG_STATUS_COMMAND, cmd & 0xffff);
  ioport_release(region);
  serial_printf("random: virtio-rng initialization failed\n");
  return -EIO;
}
