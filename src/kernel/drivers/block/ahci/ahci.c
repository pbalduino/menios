#include <kernel/ahci.h>
#include <kernel/hw.h>
#include <errno.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/block_device.h>
#include <kernel/dma.h>
#include <kernel/heap.h>
#include <kernel/arch/x86_64/idt.h>
#include <kernel/mutex.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/spinlock.h>
#include <kernel/tsc.h>

#include <stdio.h>
#include <string.h>

#ifndef AHCI_VERBOSE_LOG
#define AHCI_VERBOSE_LOG 1
#endif

#define PCI_CLASS_MASS_STORAGE 0x01
#define PCI_SUBCLASS_SATA      0x06
#define PCI_PROGIF_AHCI        0x01

#define AHCI_INVALID_GSI 0xFFFFFFFFu
#define AHCI_GHC_IE      (1u << 1)
#define AHCI_GHC_AE      (1u << 31)

#define AHCI_MAX_PORTS          32
#define AHCI_CMD_SLOT           0
#define AHCI_CMD_SLOT_MASK      (1u << AHCI_CMD_SLOT)
#define AHCI_SECTOR_SIZE        512u
#define AHCI_MAX_PRDT_ENTRIES     8u
#define AHCI_PRDT_MAX_BYTES       (4u * 1024u * 1024u)
#define AHCI_BOUNCE_BUFFER_BYTES  (512u * 1024u)
#define AHCI_LINK_WAIT_NS         (200ull * 1000ull * 1000ull)
#define AHCI_READY_TIMEOUT_NS   (500ull * 1000ull * 1000ull)
#define AHCI_COMMAND_TIMEOUT_NS (5ull * 1000ull * 1000ull * 1000ull)

#define HBA_PxCMD_ST   (1u << 0)
#define HBA_PxCMD_FRE  (1u << 4)
#define HBA_PxCMD_FR   (1u << 14)
#define HBA_PxCMD_CR   (1u << 15)

#define HBA_PxIS_DHRS  (1u << 0)
#define HBA_PxIS_PSS   (1u << 1)
#define HBA_PxIS_SDBS  (1u << 3)
#define HBA_PxIS_UFS   (1u << 4)
#define HBA_PxIS_TFES  (1u << 30)
#define HBA_PxIS_CPDS  (1u << 31)
#define HBA_PxIS_ALL   (HBA_PxIS_DHRS | HBA_PxIS_PSS | HBA_PxIS_SDBS | HBA_PxIS_UFS | HBA_PxIS_TFES | HBA_PxIS_CPDS)

#define AHCI_PORT_IRQ_MASK (HBA_PxIS_DHRS | HBA_PxIS_SDBS | HBA_PxIS_TFES | HBA_PxIS_CPDS)

#define HBA_PxSSTS_DET_PRESENT 0x03u
#define HBA_PxSSTS_IPM_ACTIVE  0x01u

#define SATA_SIG_ATA    0x00000101u
#define SATA_SIG_ATAPI  0xEB140101u
#define SATA_SIG_SEMB   0xC33C0101u
#define SATA_SIG_PM     0x96690101u

#define ATA_CMD_IDENTIFY     0xECu
#define ATA_CMD_READ_DMA_EXT 0x25u
#define ATA_CMD_WRITE_DMA_EXT 0x35u

#define ATA_STATUS_ERR 0x01u
#define ATA_STATUS_DF  0x20u
#define ATA_STATUS_DRQ 0x08u
#define ATA_STATUS_BSY 0x80u

#define AHCI_CMD_FLAG_CFL(n)   ((uint16_t)((n) & 0x1Fu))
#define AHCI_CMD_FLAG_A        (1u << 5)
#define AHCI_CMD_FLAG_W        (1u << 6)
#define AHCI_CMD_FLAG_P        (1u << 7)
#define AHCI_CMD_FLAG_R        (1u << 8)
#define AHCI_CMD_FLAG_B        (1u << 9)
#define AHCI_CMD_FLAG_C        (1u << 10)
#define AHCI_CMD_FLAG_PMP(p)   ((uint16_t)(((p) & 0xFu) << 12))

#define AHCI_CMD_FIS_LENGTH_DWORDS 5u

typedef struct ahci_hba_port {
  uint32_t clb;
  uint32_t clbu;
  uint32_t fb;
  uint32_t fbu;
  uint32_t is;
  uint32_t ie;
  uint32_t cmd;
  uint32_t reserved0;
  uint32_t tfd;
  uint32_t sig;
  uint32_t ssts;
  uint32_t sctl;
  uint32_t serr;
  uint32_t sact;
  uint32_t ci;
  uint32_t sntf;
  uint32_t fbs;
  uint32_t reserved1[11];
  uint32_t vendor[4];
} __attribute__((packed)) ahci_hba_port_t;

typedef struct ahci_hba_mem {
  uint32_t cap;
  uint32_t ghc;
  uint32_t is;
  uint32_t pi;
  uint32_t vs;
  uint32_t ccc_ctl;
  uint32_t ccc_pts;
  uint32_t em_loc;
  uint32_t em_ctl;
  uint32_t cap2;
  uint32_t bohc;
  uint8_t  reserved[0x74];
  uint8_t  vendor[0x60];
  ahci_hba_port_t ports[AHCI_MAX_PORTS];
} __attribute__((packed)) ahci_hba_mem_t;

typedef struct ahci_prdt_entry {
  uint32_t dba;
  uint32_t dbau;
  uint32_t reserved;
  uint32_t dbc;
} __attribute__((packed)) ahci_prdt_entry_t;

typedef struct ahci_command_header {
  uint16_t flags;
  uint16_t prdtl;
  uint32_t prdbc;
  uint32_t ctba;
  uint32_t ctbau;
  uint32_t reserved[4];
} __attribute__((packed)) ahci_command_header_t;

typedef struct ahci_command_table {
  uint8_t            cfis[64];
  uint8_t            acmd[16];
  uint8_t            reserved[48];
  ahci_prdt_entry_t  prdt[AHCI_MAX_PRDT_ENTRIES];
} __attribute__((packed)) ahci_command_table_t;

typedef enum {
  AHCI_PORT_STATE_EMPTY = 0,
  AHCI_PORT_STATE_ATTACHED,
  AHCI_PORT_STATE_ONLINE,
  AHCI_PORT_STATE_FAILED
} ahci_port_state_t;

typedef struct ahci_transfer_context {
  uint64_t   lba;
  uint32_t   sector_count;
  void*      buffer;
  size_t     byte_count;
  bool       write;
  phys_addr_t dma_phys;
} ahci_transfer_context_t;

struct ahci_port_t {
  ahci_controller_t*      controller;
  uint8_t                 index;
  ahci_port_state_t       state;
  volatile ahci_hba_port_t* regs;
  dma_buffer_t            cmd_list;
  dma_buffer_t            fis;
  dma_buffer_t            cmd_tables;
  dma_buffer_t            bounce;
  uint32_t                block_size;
  uint64_t                block_count;
  block_device_t          device;
  kmutex_t                lock;
  uint8_t                 flush_command;
  bool                    registered;
  bool                    dma_configured;
};

typedef struct ahci_port_t ahci_port_t;

static ahci_controller_t* controllers_head = NULL;
static size_t controllers_count = 0;
static bool ahci_initialized = false;

static const block_device_ops_t ahci_block_ops;

static bool ahci_is_candidate(uint32_t class_reg);
static void ahci_enable_memory_and_busmaster(uint16_t segment, uint8_t bus, uint8_t device, uint8_t function);
static bool ahci_register_controller(uint16_t segment,
                                     uint8_t bus,
                                     uint8_t device,
                                     uint8_t function,
                                     phys_addr_t abar_phys,
                                     uint8_t irq_line,
                                     uint8_t irq_pin);
static void ahci_controller_configure(ahci_controller_t* controller);
static bool ahci_controller_enable_interrupts(ahci_controller_t* controller);
static bool ahci_controller_interrupt(void* ctx);
static void ahci_controller_discover_ports(ahci_controller_t* controller);
static void ahci_port_initialize(ahci_port_t* port, ahci_controller_t* controller, uint8_t index);
static bool ahci_port_configure_dma(ahci_port_t* port);
static void ahci_port_shutdown_dma(ahci_port_t* port);
static bool ahci_port_device_present(ahci_port_t* port);
static bool ahci_port_start(ahci_port_t* port);
static bool ahci_port_stop(ahci_port_t* port);
static bool ahci_port_identify(ahci_port_t* port);
static bool ahci_port_read(block_device_t* device, uint64_t lba, void* buffer, size_t block_count);
static bool ahci_port_write(block_device_t* device, uint64_t lba, const void* buffer, size_t block_count);
static bool ahci_port_flush(block_device_t* device);
static bool ahci_port_transfer(ahci_port_t* port, uint64_t lba, void* buffer, size_t block_count, bool write);
static bool ahci_port_issue_command(ahci_port_t* port,
                                    const ahci_transfer_context_t* ctx,
                                    uint8_t command);
static bool ahci_port_wait_ready(ahci_port_t* port, uint64_t timeout_ns);
static bool ahci_port_wait_complete(ahci_port_t* port, uint32_t slot_mask, uint64_t timeout_ns, bool* fatal_error);
static void ahci_port_register_device(ahci_port_t* port, uint32_t device_index);
static bool ahci_port_wait_link_active(ahci_port_t* port, uint64_t timeout_ns);

static const block_device_ops_t ahci_block_ops = {
  .read_blocks = ahci_port_read,
  .write_blocks = ahci_port_write,
  .flush = ahci_port_flush,
};

static bool ahci_is_candidate(uint32_t class_reg) {
  uint8_t class_code = (class_reg >> 24) & 0xFF;
  uint8_t subclass = (class_reg >> 16) & 0xFF;
  uint8_t prog_if = (class_reg >> 8) & 0xFF;

  return class_code == PCI_CLASS_MASS_STORAGE &&
         subclass == PCI_SUBCLASS_SATA &&
         (prog_if & 0x80 ? (prog_if & 0x7F) == PCI_PROGIF_AHCI : prog_if == PCI_PROGIF_AHCI);
}

static void ahci_enable_memory_and_busmaster(uint16_t segment,
                                             uint8_t bus,
                                             uint8_t device,
                                             uint8_t function) {
  uint32_t command = pci_config_read_segment(segment, bus, device, function, PCI_CONFIG_STATUS_COMMAND);
  command |= PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_BUS_MASTER;
  pci_config_write_segment(segment, bus, device, function, PCI_CONFIG_STATUS_COMMAND, command);
}

static bool ahci_register_controller(uint16_t segment,
                                     uint8_t bus,
                                     uint8_t device,
                                     uint8_t function,
                                     phys_addr_t abar_phys,
                                     uint8_t irq_line,
                                     uint8_t irq_pin) {
  ahci_controller_t* node = kmalloc(sizeof(*node));
  if(node == NULL) {
    serial_printf("ahci: failed to allocate controller descriptor for %02x:%02x.%u\n",
                  bus,
                  device,
                  function);
    return false;
  }

  memset(node, 0, sizeof(*node));
  node->segment = segment;
  node->bus = bus;
  node->device = device;
  node->function = function;
  node->abar_phys = abar_phys;
  node->abar = (void*)physical_to_virtual(abar_phys);
  node->irq_line = irq_line;
  node->irq_pin = irq_pin;
  node->gsi = (irq_line == 0xFF) ? AHCI_INVALID_GSI : (uint32_t)irq_line;
  node->irq_configured = false;
  node->ports = NULL;
  node->port_count = 0;
  node->next = controllers_head;
  controllers_head = node;
  controllers_count++;

#if AHCI_VERBOSE_LOG
  serial_printf("ahci: controller %04x:%02x:%02x.%u mapped at phys=%llx virt=%p irq_line=%u irq_pin=%u\n",
                segment,
                bus,
                device,
                function,
                (unsigned long long)abar_phys,
                node->abar,
                irq_line,
                irq_pin);
#endif

  ahci_controller_configure(node);
  return true;
}

static bool ahci_controller_enable_interrupts(ahci_controller_t* controller) {
  if(controller->gsi == AHCI_INVALID_GSI) {
#if AHCI_VERBOSE_LOG
    serial_printf("ahci: controller %04x:%02x:%02x.%u has no valid IRQ line (pin=%u)\n",
                  controller->segment,
                  controller->bus,
                  controller->device,
                  controller->function,
                  controller->irq_pin);
#endif
    return false;
  }

  if(!controller->irq_configured) {
    irq_config_t config = {.level_triggered = true, .active_low = true};
    if(irq_register(controller->gsi, ahci_controller_interrupt, controller, &config,
                    &controller->irq_handle) != 0) {
      serial_printf("ahci: controller %04x:%02x:%02x.%u failed to route IRQ (GSI %u)\n",
                    controller->segment,
                    controller->bus,
                    controller->device,
                    controller->function,
                    controller->gsi);
      return false;
    }
    controller->irq_configured = true;
  }

  volatile ahci_hba_mem_t* hba = (volatile ahci_hba_mem_t*)controller->abar;
  uint32_t ghc = hba->ghc;
  ghc |= AHCI_GHC_IE | AHCI_GHC_AE;
  hba->ghc = ghc;

#if AHCI_VERBOSE_LOG
  serial_printf("ahci: controller %02x:%02x.%u interrupts registered on shared GSI %u\n",
                controller->bus,
                controller->device,
                controller->function,
                controller->gsi);
#endif
  return true;
}

static void ahci_controller_configure(ahci_controller_t* controller) {
  if(controller == NULL || controller->abar == NULL) {
    return;
  }

  ahci_controller_enable_interrupts(controller);
  ahci_controller_discover_ports(controller);
}

static void ahci_controller_discover_ports(ahci_controller_t* controller) {
  volatile ahci_hba_mem_t* hba = (volatile ahci_hba_mem_t*)controller->abar;
  uint32_t implemented = hba->pi;

#if AHCI_VERBOSE_LOG
  serial_printf("ahci: controller %04x:%02x:%02x.%u port bitmap=0x%08x ghc=0x%08x cap=0x%08x\n",
                controller->segment,
                controller->bus,
                controller->device,
                controller->function,
                implemented,
                hba->ghc,
                hba->cap);
#endif

  if(controller->ports != NULL) {
    return;
  }

  ahci_port_t* ports = kmalloc(sizeof(ahci_port_t) * AHCI_MAX_PORTS);
  if(ports == NULL) {
    serial_printf("ahci: unable to allocate port table for controller %02x:%02x.%u\n",
                  controller->bus,
                  controller->device,
                  controller->function);
    return;
  }

  memset(ports, 0, sizeof(ahci_port_t) * AHCI_MAX_PORTS);

  controller->ports = ports;
  controller->port_count = 0;

  for(uint32_t port_index = 0; port_index < AHCI_MAX_PORTS; port_index++) {
    if(((implemented >> port_index) & 0x1u) == 0) {
      continue;
    }

    ahci_port_t* port = &ports[port_index];
    ahci_port_initialize(port, controller, (uint8_t)port_index);

    if(port->state == AHCI_PORT_STATE_ONLINE) {
      controller->port_count++;
    }
  }
}

static void ahci_port_initialize(ahci_port_t* port, ahci_controller_t* controller, uint8_t index) {
  memset(port, 0, sizeof(*port));
  port->controller = controller;
  port->index = index;
  port->state = AHCI_PORT_STATE_EMPTY;
  port->regs = &((volatile ahci_hba_mem_t*)controller->abar)->ports[index];
  kmutex_init(&port->lock);

  if(!ahci_port_device_present(port)) {
#if AHCI_VERBOSE_LOG
    serial_printf("ahci: ctrl %02x:%02x.%u port %u no device detected (ssts=0x%08x)\n",
                  controller->bus,
                  controller->device,
                  controller->function,
                  index,
                  port->regs->ssts);
#endif
    return;
  }

  if(!ahci_port_configure_dma(port)) {
    ahci_port_shutdown_dma(port);
    return;
  }

  if(!ahci_port_start(port)) {
    ahci_port_shutdown_dma(port);
    return;
  }

  if(!ahci_port_identify(port)) {
    ahci_port_shutdown_dma(port);
    return;
  }

  ahci_port_register_device(port, controller->port_count);
  port->state = AHCI_PORT_STATE_ONLINE;
}

static bool ahci_port_device_present(ahci_port_t* port) {
  volatile ahci_hba_port_t* regs = port->regs;

  uint32_t cmd = regs->cmd;
  cmd |= (1u << 1); // SUD - Spin-up
  cmd |= (1u << 2); // POD - Power on
  regs->cmd = cmd;

  uint32_t sctl = regs->sctl;
  regs->sctl = (sctl & ~0xFu) | 0x1u;
  uint64_t wait_start = ns_from_boot();
  while((uint64_t)(ns_from_boot() - wait_start) < 1000000ull) {
    asm volatile("pause");
  }
  regs->sctl = (sctl & ~0xFu);

  if(!ahci_port_wait_link_active(port, AHCI_LINK_WAIT_NS)) {
#if AHCI_VERBOSE_LOG
    serial_printf("ahci: ctrl %02x:%02x.%u port %u link inactive (ssts=0x%08x)\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index,
                  regs->ssts);
#endif
    return false;
  }

  uint32_t sig = regs->sig;
#if AHCI_VERBOSE_LOG
  serial_printf("ahci: ctrl %02x:%02x.%u port %u link active, sig=0x%08x ssts=0x%08x\n",
                port->controller->bus,
                port->controller->device,
                port->controller->function,
                port->index,
                sig,
                regs->ssts);
#endif
  if(sig == SATA_SIG_ATAPI || sig == SATA_SIG_PM || sig == SATA_SIG_SEMB) {
    serial_printf("ahci: ctrl %02x:%02x.%u port %u unsupported device signature 0x%08x\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index,
                  sig);
    return false;
  }

  return sig == SATA_SIG_ATA;
}

static void ahci_port_clear_interrupts(ahci_port_t* port) {
  volatile ahci_hba_mem_t* hba = (volatile ahci_hba_mem_t*)port->controller->abar;
  uint32_t pending = port->regs->is;
  if(pending != 0) {
    port->regs->is = pending;
  }
  hba->is = (1u << port->index);
}

static bool ahci_wait_cmd_clear(ahci_port_t* port, uint32_t mask, uint64_t timeout_ns, const char* what);

static bool ahci_port_wait_link_active(ahci_port_t* port, uint64_t timeout_ns) {
  useconds_t start = ns_from_boot();

  while(true) {
    uint32_t ssts = port->regs->ssts;
    uint32_t det = ssts & 0x0Fu;
    uint32_t ipm = (ssts >> 8) & 0x0Fu;

    if(det == HBA_PxSSTS_DET_PRESENT && ipm == HBA_PxSSTS_IPM_ACTIVE) {
      return true;
    }

    if(((uint64_t)ns_from_boot() - (uint64_t)start) > timeout_ns) {
      return false;
    }

    asm volatile("pause");
  }
}

static bool ahci_port_stop(ahci_port_t* port) {
  volatile ahci_hba_port_t* regs = port->regs;

  uint32_t cmd = regs->cmd;
  cmd &= ~HBA_PxCMD_ST;
  regs->cmd = cmd;

  if(!ahci_wait_cmd_clear(port, HBA_PxCMD_CR, AHCI_READY_TIMEOUT_NS, "CR")) {
    port->state = AHCI_PORT_STATE_FAILED;
    return false;
  }

  cmd = regs->cmd;
  cmd &= ~HBA_PxCMD_FRE;
  regs->cmd = cmd;

  if(!ahci_wait_cmd_clear(port, HBA_PxCMD_FR, AHCI_READY_TIMEOUT_NS, "FR")) {
    port->state = AHCI_PORT_STATE_FAILED;
    return false;
  }
  return true;
}

static bool ahci_port_configure_dma(ahci_port_t* port) {
  if(!ahci_port_stop(port)) {
    return false;
  }

  if(!dma_alloc_default(&port->cmd_list, sizeof(ahci_command_header_t) * 32)) {
    serial_printf("ahci: ctrl %02x:%02x.%u port %u failed to allocate command list\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index);
    return false;
  }

  if(!dma_buffer_alloc(&port->fis, 256, 256, DMA_DEFAULT_MAX_PHYS, true)) {
    serial_printf("ahci: ctrl %02x:%02x.%u port %u failed to allocate FIS buffer\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index);
    return false;
  }

  size_t table_size = sizeof(ahci_command_table_t);
  size_t total_table_bytes = table_size * 32;
  if(!dma_buffer_alloc(&port->cmd_tables, total_table_bytes, 128, DMA_DEFAULT_MAX_PHYS, true)) {
    serial_printf("ahci: ctrl %02x:%02x.%u port %u failed to allocate command tables\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index);
    return false;
  }

  if(!dma_buffer_alloc(&port->bounce,
                       AHCI_BOUNCE_BUFFER_BYTES,
                       DMA_DEFAULT_ALIGNMENT,
                       DMA_DEFAULT_MAX_PHYS,
                       true)) {
    serial_printf("ahci: ctrl %02x:%02x.%u port %u failed to allocate bounce buffer\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index);
    return false;
  }

  volatile ahci_hba_port_t* regs = port->regs;

  regs->clb  = (uint32_t)(port->cmd_list.phys & 0xFFFFFFFFull);
  regs->clbu = (uint32_t)(port->cmd_list.phys >> 32);
  regs->fb   = (uint32_t)(port->fis.phys & 0xFFFFFFFFull);
  regs->fbu  = (uint32_t)(port->fis.phys >> 32);
  port->dma_configured = true;

  memset((void*)port->cmd_list.virt, 0, port->cmd_list.size);
  memset((void*)port->fis.virt, 0, port->fis.size);
  memset((void*)port->cmd_tables.virt, 0, port->cmd_tables.size);

  regs->ie = AHCI_PORT_IRQ_MASK;
  regs->serr = 0xFFFFFFFFu;
  ahci_port_clear_interrupts(port);

  return true;
}

static void ahci_port_shutdown_dma(ahci_port_t* port) {
  if(port->dma_configured) {
    if(!ahci_port_stop(port)) {
      // Keep all DMA memory pinned until the controller can be safely stopped.
      serial_printf("ahci: port %u retaining DMA buffers after stop timeout\n", port->index);
      return;
    }
    port->regs->ie = 0;
    port->regs->clb = 0;
    port->regs->clbu = 0;
    port->regs->fb = 0;
    port->regs->fbu = 0;
    port->dma_configured = false;
  }
  if(port->cmd_tables.virt) {
    dma_buffer_free(&port->cmd_tables);
  }
  if(port->bounce.virt) {
    dma_buffer_free(&port->bounce);
  }
  if(port->fis.virt) {
    dma_buffer_free(&port->fis);
  }
  if(port->cmd_list.virt) {
    dma_buffer_free(&port->cmd_list);
  }
}

static bool ahci_port_start(ahci_port_t* port) {
  if(port->state == AHCI_PORT_STATE_FAILED) {
    return false;
  }
  volatile ahci_hba_port_t* regs = port->regs;
  uint32_t cmd = regs->cmd;

  cmd |= HBA_PxCMD_FRE;
  regs->cmd = cmd;

  cmd |= HBA_PxCMD_ST;
  regs->cmd = cmd;

  return true;
}

static bool ahci_port_wait_ready(ahci_port_t* port, uint64_t timeout_ns) {
  useconds_t start = ns_from_boot();
  volatile ahci_hba_port_t* regs = port->regs;

  while((regs->tfd & (ATA_STATUS_BSY | ATA_STATUS_DRQ)) != 0) {
    if(((uint64_t)ns_from_boot() - (uint64_t)start) > timeout_ns) {
      return false;
    }
    asm volatile("pause");
  }

  return true;
}

static bool ahci_wait_cmd_clear(ahci_port_t* port, uint32_t mask, uint64_t timeout_ns, const char* what) {
  volatile ahci_hba_port_t* regs = port->regs;
  uint64_t start = ns_from_boot();

  while((regs->cmd & mask) != 0) {
    if(((uint64_t)ns_from_boot() - start) > timeout_ns) {
      serial_printf("ahci: ctrl %02x:%02x.%u port %u timeout waiting for %s clear (cmd=0x%08x)\n",
                    port->controller->bus,
                    port->controller->device,
                    port->controller->function,
                    port->index,
                    what,
                    regs->cmd);
      return false;
    }
    asm volatile("pause");
  }

  return true;
}

static ahci_command_header_t* ahci_port_command_header(ahci_port_t* port, uint32_t slot) {
  return &((ahci_command_header_t*)port->cmd_list.virt)[slot];
}

static ahci_command_table_t* ahci_port_command_table(ahci_port_t* port, uint32_t slot) {
  size_t table_size = sizeof(ahci_command_table_t);
  uint8_t* base = (uint8_t*)port->cmd_tables.virt;
  return (ahci_command_table_t*)(base + (table_size * slot));
}

static void ahci_fill_fis_command(ahci_command_table_t* table,
                                  const ahci_transfer_context_t* ctx,
                                  uint8_t command) {
  memset(table->cfis, 0, sizeof(table->cfis));

  table->cfis[0] = 0x27;            // Register – Host to Device FIS
  table->cfis[1] = (1u << 7);       // Command
  table->cfis[2] = command;
  table->cfis[3] = 0;

  uint64_t lba = ctx->lba;
  table->cfis[4] = (uint8_t)(lba & 0xFFu);
  table->cfis[5] = (uint8_t)((lba >> 8) & 0xFFu);
  table->cfis[6] = (uint8_t)((lba >> 16) & 0xFFu);
  table->cfis[7] = (uint8_t)(0x40u);  // LBA mode
  table->cfis[8] = (uint8_t)((lba >> 24) & 0xFFu);
  table->cfis[9] = (uint8_t)((lba >> 32) & 0xFFu);
  table->cfis[10] = (uint8_t)((lba >> 40) & 0xFFu);

  uint16_t count = (uint16_t)ctx->sector_count;
  table->cfis[12] = (uint8_t)(count & 0xFFu);
  table->cfis[13] = (uint8_t)((count >> 8) & 0xFFu);
}

static bool ahci_port_issue_command(ahci_port_t* port,
                                    const ahci_transfer_context_t* ctx,
                                    uint8_t command) {
  if(port->state == AHCI_PORT_STATE_FAILED) {
    return false;
  }
  if(!ahci_port_wait_ready(port, AHCI_READY_TIMEOUT_NS)) {
    port->state = AHCI_PORT_STATE_FAILED;
    serial_printf("ahci: ctrl %02x:%02x.%u port %u timeout waiting for device ready\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index);
    return false;
  }

  ahci_command_header_t* header = ahci_port_command_header(port, AHCI_CMD_SLOT);
  ahci_command_table_t* table = ahci_port_command_table(port, AHCI_CMD_SLOT);

  memset(header, 0, sizeof(*header));
  memset(table, 0, sizeof(*table));
  ahci_fill_fis_command(table, ctx, command);

  header->flags = AHCI_CMD_FLAG_CFL(AHCI_CMD_FIS_LENGTH_DWORDS) | AHCI_CMD_FLAG_PMP(0);
  if(ctx->write) {
    header->flags |= AHCI_CMD_FLAG_W;
  }
  header->prdtl = ctx->byte_count ? 1 : 0;
  header->prdbc = 0;
  size_t table_offset = sizeof(ahci_command_table_t) * AHCI_CMD_SLOT;
  phys_addr_t table_phys = port->cmd_tables.phys + table_offset;
  header->ctba = (uint32_t)(table_phys & 0xFFFFFFFFull);
  header->ctbau = (uint32_t)(table_phys >> 32);

  ahci_prdt_entry_t* prdt = &table->prdt[0];
  prdt->dba = (uint32_t)(ctx->dma_phys & 0xFFFFFFFFull);
  prdt->dbau = (uint32_t)(ctx->dma_phys >> 32);
  if(ctx->byte_count > AHCI_PRDT_MAX_BYTES || (!ctx->byte_count && command != port->flush_command)) {
    serial_printf("ahci: ctrl %02x:%02x.%u port %u invalid transfer length %zu\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index,
                  ctx->byte_count);
    return false;
  }
  if(ctx->byte_count) { prdt->dbc = (uint32_t)(ctx->byte_count - 1) | (1u << 31); }
  prdt->reserved = 0;

  volatile ahci_hba_port_t* regs = port->regs;
  regs->ci = 0;
  ahci_port_clear_interrupts(port);

  regs->ci = AHCI_CMD_SLOT_MASK;

  bool fatal_error = false;
  bool completed = ahci_port_wait_complete(port, AHCI_CMD_SLOT_MASK, AHCI_COMMAND_TIMEOUT_NS, &fatal_error);

  if(!completed || fatal_error) {
    // A timed-out command may still own the descriptors and bounce buffer.
    port->state = AHCI_PORT_STATE_FAILED;
    serial_printf("ahci: ctrl %02x:%02x.%u port %u command 0x%02x failed (ci=0x%08x is=0x%08x tfd=0x%08x)\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index,
                  command,
                  regs->ci,
                  regs->is,
                  regs->tfd);
    return false;
  }

  return true;
}

static bool ahci_port_wait_complete(ahci_port_t* port,
                                    uint32_t slot_mask,
                                    uint64_t timeout_ns,
                                    bool* fatal_error) {
  volatile ahci_hba_port_t* regs = port->regs;
  volatile ahci_hba_mem_t* hba = (volatile ahci_hba_mem_t*)port->controller->abar;
  useconds_t start = ns_from_boot();

  if(fatal_error) {
    *fatal_error = false;
  }

  while(true) {
    uint32_t ci = regs->ci;
    uint32_t is = regs->is;

    if((ci & slot_mask) == 0) {
      if(is != 0) {
        regs->is = is;
      }
      hba->is = (1u << port->index);

      if(is & HBA_PxIS_TFES) {
        if(fatal_error) {
          *fatal_error = true;
        }
        regs->serr = regs->serr;
        return false;
      }

      if(regs->tfd & (ATA_STATUS_ERR | ATA_STATUS_DF)) {
        return false;
      }

      return true;
    }

    if(is & HBA_PxIS_TFES) {
      regs->is = is;
      hba->is = (1u << port->index);
      regs->serr = regs->serr;
      if(fatal_error) {
        *fatal_error = true;
      }
      return false;
    }

    if(((uint64_t)ns_from_boot() - (uint64_t)start) > timeout_ns) {
      if(fatal_error) {
        *fatal_error = true;
      }
      return false;
    }

    asm volatile("pause");
  }
}

static bool ahci_port_identify(ahci_port_t* port) {
  // Use port-owned memory so failed commands cannot outlive a local DMA buffer.
  if(port->bounce.virt == NULL || port->bounce.size < AHCI_SECTOR_SIZE) {
    return false;
  }

  ahci_transfer_context_t ctx = {
    .lba = 0,
    .sector_count = 1,
    .buffer = port->bounce.virt,
    .byte_count = AHCI_SECTOR_SIZE,
    .write = false,
    .dma_phys = port->bounce.phys,
  };

  bool ok = ahci_port_issue_command(port, &ctx, ATA_CMD_IDENTIFY);
  if(!ok) {
    return false;
  }

  uint16_t* identify = (uint16_t*)port->bounce.virt;
  // IDENTIFY word 83 advertises FLUSH CACHE EXT (bit 13) and FLUSH CACHE (12).
  if((identify[83] & 0xc000) == 0x4000) {
    if(identify[83] & (1u << 13)) { port->flush_command = 0xea; }
    else if(identify[83] & (1u << 12)) { port->flush_command = 0xe7; }
  }
  uint64_t sectors_48 = ((uint64_t)identify[103] << 48) |
                        ((uint64_t)identify[102] << 32) |
                        ((uint64_t)identify[101] << 16) |
                        (uint64_t)identify[100];

  if(sectors_48 == 0) {
    uint64_t sectors_28 = ((uint64_t)identify[61] << 16) | (uint64_t)identify[60];
    sectors_48 = sectors_28;
  }

  port->block_size = AHCI_SECTOR_SIZE;
  port->block_count = sectors_48;

  return port->block_count != 0;
}

static void ahci_port_register_device(ahci_port_t* port, uint32_t device_index) {
  const char prefix[] = "sata";
  size_t prefix_len = sizeof(prefix) - 1;
  size_t pos = 0;

  memset(port->device.name, 0, sizeof(port->device.name));

  while(pos < prefix_len && pos < sizeof(port->device.name) - 1) {
    port->device.name[pos] = prefix[pos];
    pos++;
  }

  uint32_t value = device_index;
  char digits[16];
  size_t digit_count = 0;

  if(value == 0) {
    digits[digit_count++] = '0';
  } else {
    while(value > 0 && digit_count < sizeof(digits)) {
      digits[digit_count++] = (char)('0' + (value % 10u));
      value /= 10u;
    }
  }

  while(digit_count > 0 && pos < sizeof(port->device.name) - 1) {
    port->device.name[pos++] = digits[--digit_count];
  }

  port->device.name[pos] = '\0';
  port->device.block_size = port->block_size;
  port->device.block_count = port->block_count;
  port->device.ops = &ahci_block_ops;
  port->device.driver_ctx = port;
  port->device.next = NULL;

  if(block_device_register(&port->device)) {
    port->registered = true;
    hardware_publish("SATA", port->device.name, (hardware_binding_t){"SATA disk", "ahci", 0},
                     "pci=%04x:%02x:%02x.%x port=%u sectors=%llu sector_bytes=%u",
                     port->controller->segment, port->controller->bus, port->controller->device,
                     port->controller->function, port->index, port->block_count, port->block_size);
    serial_printf("ahci: registered block device '%s' (%llu MiB)\n",
                  port->device.name,
                  (unsigned long long)((port->block_count * (uint64_t)port->block_size) / (1024ull * 1024ull)));
  } else {
    serial_printf("ahci: failed to register block device for ctrl %02x:%02x.%u port %u\n",
                  port->controller->bus,
                  port->controller->device,
                  port->controller->function,
                  port->index);
  }
}

static bool ahci_port_transfer(ahci_port_t* port, uint64_t lba, void* buffer, size_t block_count, bool write) {
  if(port->state == AHCI_PORT_STATE_FAILED || block_count == 0 || buffer == NULL || port->bounce.virt == NULL) {
    return false;
  }

  size_t max_chunk_sectors = port->bounce.size / AHCI_SECTOR_SIZE;
  if(max_chunk_sectors == 0) {
    return false;
  }

  size_t sectors_remaining = block_count;
  uint64_t current_lba = lba;
  uint8_t* user_ptr = (uint8_t*)buffer;

  while(sectors_remaining > 0) {
    size_t chunk_sectors = sectors_remaining > max_chunk_sectors ? max_chunk_sectors : sectors_remaining;
    size_t chunk_bytes = chunk_sectors * AHCI_SECTOR_SIZE;

    if(write) {
      memcpy(port->bounce.virt, user_ptr, chunk_bytes);
    }

    ahci_transfer_context_t tmp_ctx = {
      .lba = current_lba,
      .sector_count = (uint32_t)chunk_sectors,
      .buffer = port->bounce.virt,
      .byte_count = chunk_bytes,
      .write = write,
      .dma_phys = port->bounce.phys,
    };

    uint8_t command = write ? ATA_CMD_WRITE_DMA_EXT : ATA_CMD_READ_DMA_EXT;
    if(!ahci_port_issue_command(port, &tmp_ctx, command)) {
      return false;
    }

    if(!write) {
      memcpy(user_ptr, port->bounce.virt, chunk_bytes);
    }

    user_ptr += chunk_bytes;
    current_lba += chunk_sectors;
    sectors_remaining -= chunk_sectors;
  }

  return true;
}

static bool ahci_port_read(block_device_t* device, uint64_t lba, void* buffer, size_t block_count) {
  if(device == NULL || buffer == NULL || block_count == 0) {
    return false;
  }

  ahci_port_t* port = (ahci_port_t*)device->driver_ctx;
  if(port == NULL) {
    return false;
  }

  kmutex_lock(&port->lock);
  bool result = ahci_port_transfer(port, lba, buffer, block_count, false);
  kmutex_unlock(&port->lock);
  return result;
}

static bool ahci_port_write(block_device_t* device, uint64_t lba, const void* buffer, size_t block_count) {
  if(device == NULL || buffer == NULL || block_count == 0) {
    return false;
  }

  ahci_port_t* port = (ahci_port_t*)device->driver_ctx;
  if(port == NULL) {
    return false;
  }

  kmutex_lock(&port->lock);
  bool result = ahci_port_transfer(port, lba, (void*)buffer, block_count, true);
  kmutex_unlock(&port->lock);
  return result;
}

static bool ahci_port_flush(block_device_t* device) {
  ahci_port_t* port = device ? device->driver_ctx : NULL;
  if(!port || !port->flush_command) { return false; }
  ahci_transfer_context_t no_data = {0};
  kmutex_lock(&port->lock);
  bool ok = ahci_port_issue_command(port, &no_data, port->flush_command);
  kmutex_unlock(&port->lock);
  return ok;
}

static bool ahci_controller_interrupt(void* ctx) {
  ahci_controller_t* controller = ctx;
  if(!controller->irq_configured || controller->abar == NULL) {
    return false;
  }
  volatile ahci_hba_mem_t* hba = (volatile ahci_hba_mem_t*)controller->abar;
  uint32_t pending = hba->is;
  if(pending == 0) {
    return false;
  }

  uint32_t active_ports = pending & hba->pi;
  for(uint32_t port_index = 0; port_index < AHCI_MAX_PORTS; port_index++) {
    if(((active_ports >> port_index) & 1u) == 0) {
      continue;
    }
    volatile ahci_hba_port_t* regs = &hba->ports[port_index];
    uint32_t port_pending = regs->is;
    if(port_pending & HBA_PxIS_TFES) {
      regs->serr = regs->serr;
    }
    regs->is = port_pending;
  }
  hba->is = pending;
  // The shared dispatcher acknowledges PIC/APIC exactly once for all subscribers.
  return true;
}

void ahci_irq_handler(void) {
  // Retain the legacy IDT entry point; new controllers use irq_register above.
  for(ahci_controller_t* controller = controllers_head; controller != NULL; controller = controller->next) {
    ahci_controller_interrupt(controller);
  }
  apic_send_eoi();
}

void ahci_initialize(void) {
  if(ahci_initialized) {
    return;
  }

  controllers_head = NULL;
  controllers_count = 0;
  ahci_initialized = true;
}

ahci_controller_t* ahci_controllers(void) {
  return controllers_head;
}

size_t ahci_controller_count(void) {
  return controllers_count;
}

int ahci_pci_probe(const pci_device_location_t* location,
                    uint32_t vendor_device,
                    uint32_t class_reg) {
  if(location == NULL) {
    return -ENODEV;
  }

  if(!ahci_initialized) {
    ahci_initialize();
  }

  if(!ahci_is_candidate(class_reg)) {
    return -ENODEV;
  }

  for(ahci_controller_t* controller = controllers_head; controller != NULL; controller = controller->next) {
    if(controller->segment == location->segment &&
       controller->bus == location->bus &&
       controller->device == location->device &&
       controller->function == location->function) {
      return 0;
    }
  }

  uint32_t bar5 = pci_config_read_segment(location->segment,
                                          location->bus,
                                          location->device,
                                          location->function,
                                          PCI_CONFIG_BAR5);
  if((bar5 & 0xFFFFFFF0u) == 0) {
    return -ENXIO;
  }

  uint32_t intr_line = pci_config_read_segment(location->segment,
                                               location->bus,
                                               location->device,
                                               location->function,
                                               PCI_CONFIG_INTERRUPT_LINE);

  uint8_t irq_line = (uint8_t)(intr_line & 0xFF);
  uint8_t irq_pin = (uint8_t)((intr_line >> 8) & 0xFF);

  phys_addr_t abar_phys = (phys_addr_t)(bar5 & ~0xFu);
  ahci_enable_memory_and_busmaster(location->segment,
                                   location->bus,
                                   location->device,
                                   location->function);
  bool claimed = ahci_register_controller(location->segment,
                           location->bus,
                           location->device,
                           location->function,
                           abar_phys,
                           irq_line,
                           irq_pin);

#if AHCI_VERBOSE_LOG
  serial_printf("ahci: registered controller %04x:%02x:%02x.%u vendor=0x%04x device=0x%04x\n",
                location->segment,
                location->bus,
                location->device,
                location->function,
                vendor_device & 0xFFFF,
                (vendor_device >> 16) & 0xFFFF);
#endif

  serial_printf("ahci: discovered %lu controller(s)\n", (unsigned long)controllers_count);
  return claimed ? 0 : -ENOMEM;
}
