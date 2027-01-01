#include <kernel/arch/x86_64/apic.h>
#include <kernel/drivers/input/pointer.h>
#include <kernel/drivers/input/ps2.h>
#include <kernel/drivers/input/ps2mouse.h>
#include <kernel/irq.h>
#include <kernel/kernel.h>
#include <kernel/tsc.h>
#include <string.h>

static pointer_source_t* mouse;
static struct irq_handle* interrupt;
static uint8_t packet[4], used, protocol;

static bool aux_reply(uint8_t* byte) {
  uint64_t start = ns_from_boot();
  do {
    uint8_t status = inb(PS2_COMMAND_PORT);
    if ((status & 0x21) == 0x21) {
      *byte = inb(PS2_DATA_PORT);
      return !(status & 0xc0);
    }
    asm volatile("pause");
  } while ((uint64_t)ns_from_boot() - start < 100000000);
  return false;
}
static bool aux_command(uint8_t command) {
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (!ps2_wait_write()) return false;
    outb(PS2_COMMAND_PORT, 0xd4);
    if (!ps2_wait_write()) return false;
    outb(PS2_DATA_PORT, command);
    uint8_t ack;
    if (!aux_reply(&ack)) return false;
    if (ack == 0xfa) return true;
    if (ack != 0xfe) return false;
  }
  return false;
}
static bool rate(unsigned value) { return aux_command(0xf3) && aux_command(value); }
static bool identify(void) { return aux_command(0xf2) && aux_reply(&protocol); }

static bool mouse_interrupt(void* unused) {
  (void)unused;
  uint8_t status = inb(PS2_COMMAND_PORT);
  if ((status & 0x21) != 0x21) return false;
  uint8_t byte = inb(PS2_DATA_PORT);
  if (status & 0xc0) { used = 0; return true; }
  if (!used && !(byte & 8)) return true;
  packet[used++] = byte;
  if (used != (protocol ? 4 : 3)) return true;
  used = 0;
  uint8_t state = packet[0];
  int dx = packet[1] - ((state & 0x10) ? 256 : 0);
  int dy = packet[2] - ((state & 0x20) ? 256 : 0);
  unsigned buttons = state & 7;
  int wheel = 0;
  if (protocol == 3) wheel = (int8_t)packet[3];
  if (protocol == 4) {
    wheel = (packet[3] & 7) - (packet[3] & 8);
    buttons |= (packet[3] & 0x30) >> 1;
  }
  pointer_motion(mouse, state & 0x40 ? 0 : dx, state & 0x80 ? 0 : -dy, -wheel, 0, buttons, 0);
  return true;
}

/* Both 8042 interrupts and the first port are disabled by the caller. */
bool ps2mouse_start(void) {
  if (mouse) return true;
  if (!ps2_wait_write()) return false;
  outb(PS2_COMMAND_PORT, 0xa8);
  if (!aux_command(0xf6) || !rate(200) || !rate(100) || !rate(80) || !identify())
    return false;
  if (protocol == 3 && (!rate(200) || !rate(200) || !rate(80) || !identify()))
    return false;
  if ((protocol != 0 && protocol != 3 && protocol != 4) ||
      !rate(100) || !aux_command(0xe8) || !aux_command(2))
    return false;
  uint16_t flags;
  uint32_t gsi = apic_resolve_isa_irq(12, &flags);
  irq_config_t config = {.level_triggered = (flags & 12) == 12, .active_low = (flags & 3) == 3};
  if (irq_register(gsi, mouse_interrupt, NULL, &config, &interrupt)) return false;
  menios_pointer_device_t info = {.transport = MENIOS_POINTER_PS2};
  strcpy(info.name, protocol == 4 ? "Explorer mouse" : protocol == 3 ? "Wheel mouse" : "Standard mouse");
  mouse = pointer_attach(&info);
  used = 0;
  if (mouse && aux_command(0xf4)) return true;
  ps2mouse_shutdown();
  return false;
}

void ps2mouse_shutdown(void) {
  if (!interrupt) return;
  if (ps2_wait_write()) outb(PS2_COMMAND_PORT, 0xa7);
  irq_unregister(interrupt);
  interrupt = NULL;
  pointer_detach(mouse);
  mouse = NULL;
}
