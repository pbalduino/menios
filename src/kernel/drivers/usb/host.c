#include <errno.h>
#include <kernel/usb.h>
#include <kernel/thread.h>
#include <kernel/kernel.h>
#include <kernel/proc.h>
#include <kernel/tsc.h>
#include <kernel/irq.h>
#include <usb/usb.h>
#include "xhci.h"
#include "ehci.h"

static kthread_t worker;
/* USB INTx and this service thread run on the bootstrap CPU. Publish a waiter
 * only around this timed park, never while it is blocked on a bus operation. */
static proc_info_p poll_waiter;
static bool interrupt_pending;
kmutex_t usb_bus_lock;
extern hci_t* usb_hcs;

static uint32_t cfg(const pci_device_location_t* p, unsigned off) {
  return pci_config_read_segment(p->segment, p->bus, p->device, p->function, off);
}
static void set_cfg(const pci_device_location_t* p, unsigned off, uint32_t value) {
  pci_config_write_segment(p->segment, p->bus, p->device, p->function, off, value);
}

typedef struct {
  volatile uint32_t *op, *iman;
  struct irq_handle* irq;
  bool xhci;
} usb_interrupt_t;

static bool usb_interrupt(void* arg) {
  usb_interrupt_t* host = arg;
  if (host->xhci) {
    if (!(*host->iman & 1))
      return false;
    host->op[1] = 8; /* EINT */
    *host->iman = 3; /* acknowledge pending, keep enabled */
  } else {
    unsigned pending = host->op[1] & host->op[2] & 7;
    if (!pending)
      return false;
    host->op[1] = pending;
  }
  interrupt_pending = true;
  if (poll_waiter && poll_waiter->state == PROC_STATE_SLEEPING && poll_waiter != current)
    proc_mark_ready(poll_waiter);
  return true;
}

/* EHCI extended capabilities live in PCI config space, xHCI's in BAR0. */
static int take_ownership(const pci_device_location_t* pci, volatile uint32_t* mmio, unsigned size,
                          bool xhci) {
  unsigned offset = xhci ? (mmio[4] >> 16) * 4 : (mmio[2] >> 8) & 255;
  for (unsigned i = 0; offset && i < 256; i++) {
    if ((offset & 3) || offset < (xhci ? 0x20u : 0x40u) || offset > (xhci ? size : 256u) - 8)
      return -EINVAL;
    volatile uint32_t* cap = mmio + offset / 4;
    uint32_t value = xhci ? *cap : cfg(pci, offset);
    if ((value & 255) == 1) {
      if (xhci)
        *cap = value | (1u << 24);
      else
        set_cfg(pci, offset, value | (1u << 24));
      for (unsigned tries = 0; tries < 1000; ++tries) {
        if (!((xhci ? *cap : cfg(pci, offset)) & (1u << 16))) {
          if (xhci)
            cap[1] = 0;
          else
            set_cfg(pci, offset + 4, 0);
          return 0;
        }
        mdelay(1);
      }
      return -ETIMEDOUT;
    }
    unsigned next = (value >> 8) & 255;
    offset = next && xhci ? offset + next * 4 : next;
  }
  return offset ? -EINVAL : 0;
}

int usb_pci_probe(const pci_device_location_t* pci, uint32_t id, uint8_t interface) {
  bool xhci = interface == 0x30;
  unsigned cmd = cfg(pci, 4) & 0xffff;
  uint32_t bar = cfg(pci, 0x10);
  bool wide = (bar & 7) == 4;
  if ((bar & 7) && !wide)
    return -ENODEV;
  uint32_t high = wide ? cfg(pci, 0x14) : 0;
  uint64_t base = ((uint64_t)high << 32) | (bar & ~15u);
  if (!base)
    return -ENODEV;
  set_cfg(pci, 4, cmd & ~7u);
  set_cfg(pci, 0x10, UINT32_MAX);
  if (wide)
    set_cfg(pci, 0x14, UINT32_MAX);
  uint64_t mask = ((uint64_t)(wide ? cfg(pci, 0x14) : UINT32_MAX) << 32) | (cfg(pci, 0x10) & ~15u);
  set_cfg(pci, 0x10, bar);
  if (wide)
    set_cfg(pci, 0x14, high);
  set_cfg(pci, 4, cmd);
  uint64_t size = ~mask + 1;
  if (size < 256 || size > (1u << 24) || (size & (size - 1)) || (base & (size - 1)) ||
      UINT64_MAX - base < size - 1)
    return -EINVAL;
  uintptr_t va = physical_to_virtual(base);
  for (size_t i = 0; i < size; i += PAGE_SIZE) {
    if (virtual_to_physical(va + i) != base + i)
      return -EFAULT;
  }
  volatile uint32_t* regs = (void*)va;
  set_cfg(pci, 4, cmd | PCI_COMMAND_MEMORY_SPACE);
  int result = take_ownership(pci, regs, size, xhci);
  if (result)
    goto restore;
  unsigned caplen = regs[0] & 255;
  unsigned ports = xhci ? regs[1] >> 24 : regs[1] & 15;
  if (!ports || caplen < (xhci ? 32u : 12u) || (caplen & 3) ||
      caplen + (xhci ? 0x400 + ports * 16 : 0x44 + ports * 4) > size ||
      (xhci && ((regs[6] & 31) || (regs[5] & 3) || regs[6] > size - 64 ||
                (uint64_t)regs[5] + 4 * (1 + (regs[1] & 255)) > size))) {
    result = -EINVAL;
    goto restore;
  }
  set_cfg(pci, 4, cmd | PCI_COMMAND_MEMORY_SPACE | (1u << 10));
  volatile uint32_t* op = regs + caplen / 4;
  /* Stop firmware schedules before enabling DMA from our own descriptors. */
  op[0] &= ~1u;
  unsigned wait = 1000;
  while (wait && !(op[1] & (xhci ? 1u : 1u << 12))) {
    mdelay(1);
    --wait;
  }
  if (!wait) {
    result = -ETIMEDOUT;
    goto restore;
  }
  if (!xhci) {
    op[0] = 2;
    wait = 1000;
    while (wait && (op[0] & 2)) {
      mdelay(1);
      --wait;
    }
    if (!wait) {
      result = -ETIMEDOUT;
      goto restore;
    }
  }
  set_cfg(pci, 4, cmd | 6 | (1u << 10));
  hci_t* hc = xhci ? xhci_init(base) : ehci_init(base);
  if (!hc) {
    result = -EIO;
    goto restore;
  }
  if (xhci && id == 0x000d1b36)
    hc->devices[0]->quirks |= USB_QUIRK_HUB_NO_USBSTS_PCD;
  unsigned line = cfg(pci, 0x3c);
  usb_interrupt_t* intr = calloc(1, sizeof(*intr));
  irq_config_t irq = {.active_low = true, .level_triggered = true};
  if (intr && (line & 255) && (line & 255) < 255 && (line & 0xff00)) {
    intr->op = op;
    intr->xhci = xhci;
    intr->iman = xhci ? regs + regs[6] / 4 + 8 : NULL;
    if (!irq_register(line & 255, usb_interrupt, intr, &irq, &intr->irq)) {
      if (xhci) {
        *intr->iman = 3;
        op[0] |= 4;
      } else
        op[2] = 7;
      set_cfg(pci, 4, (cmd | 6) & ~(1u << 10));
    }
  }
  bool routed = intr && intr->irq;
  if (!routed)
    free(intr);
  serial_printf("usb: %s ready, %u ports, irq=%d\n", xhci ? "xHCI" : "EHCI", ports,
                routed ? (int)(line & 255) : -1);
  return 0;
restore:
  set_cfg(pci, 4, cmd);
  return result;
}

void usb_storage_reap(void);
static int poll_buses(void* unused) {
  (void)unused;
  for (;;) {
    kmutex_lock(&usb_bus_lock);
    usb_poll();
    kmutex_unlock(&usb_bus_lock);
    usb_storage_reap();
    uint64_t flags = interrupts_save_disable();
    if (!interrupt_pending) {
      poll_waiter = current;
      proc_park_until(unix_time_us() + 8000);
      proc_wait_parked();
      poll_waiter = NULL;
    }
    interrupt_pending = false;
    interrupts_restore(flags);
  }
  return 0;
}
void usb_start_worker(void) {
  if (usb_hcs && kthread_create(&worker, "usb", poll_buses, NULL) != 0)
    serial_printf("usb: could not start bus worker\n");
}
