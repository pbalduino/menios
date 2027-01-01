#include <kernel/input.h>
#include <kernel/tsc.h>
#include <usb/urb.h>
#include "report.h"

#include <kernel/drivers/input/pointer.h>
#include "inventory.h"

typedef struct {
  endpoint_t* ep;
  usb_urb_t urb;
  u8 packet[1024];
  keyboard_state_t keyboard;
  hid_layout_t* layout;
  u8 down[32], leds, repeat;
  uint64_t repeat_at;
  unsigned buttons;
  bool mouse;
  pointer_source_t* source;
} hid_t;

/* USB keyboard page usages to Set 1. Bit 7 denotes the E0 prefix. */
static const u8 set1[256] = {
    [4] = 30,   48,   46,   32,   18,   33,          34,   35,   23,   36, 37,   38, 50,         49,
    24,         25,   16,   19,   31,   20,          22,   47,   17,   45, 21,   44, [30] = 2,   3,
    4,          5,    6,    7,    8,    9,           10,   11,   28,   1,  14,   15, 57,         12,
    13,         26,   27,   43,   43,   39,          40,   41,   51,   52, 53,   58, [58] = 59,  60,
    61,         62,   63,   64,   65,   66,          67,   68,   87,   88, 0xb7, 70, 0,          0xd2,
    0xc7,       0xc9, 0xd3, 0xcf, 0xd1, [79] = 0xcd, 0xcb, 0xd0, 0xc8, 69, 0xb5, 55, 74,         78,
    0x9c,       79,   80,   81,   75,   76,          77,   71,   72,   73, 82,   83, [100] = 86, 0xdd,
    [224] = 29, 42,   56,   0xdb, 0x9d, 54,          0xb8, 0xdc};

static void key(hid_t* h, unsigned usage, bool pressed) {
  u8 code = set1[usage];
  if (code)
    keyboard_set1(&h->keyboard, code & 127, code >> 7, pressed);
}
static int hid_request(usbdev_t* dev, u8 request, u16 value, u8* data, u16 size) {
  bool get = request == 1; /* HID GET_REPORT */
  dev_req_t setup = {.bmRequestType = get ? 0xa1 : 0x21,
                     .bRequest = request,
                     .wValue = value,
                     .wIndex = dev->interface->bInterfaceNumber,
                     .wLength = size};
  return dev->controller->control(dev, get ? IN : OUT, sizeof(setup), &setup, size, data);
}
static void set_wheel_resolution(hid_t* h) {
  for (unsigned i = 0; i < h->layout->feature_count; ++i) {
    hid_feature_t* r = &h->layout->features[i];
    if (!r->has_multiplier) continue;
    size_t len = (r->bits + 7) / 8 + h->layout->numbered;
    u8 data[1025];
    u16 feature = 0x300 | r->id;
    /* Preserve vendor and unrelated fields sharing this report. */
    if (hid_request(h->ep->dev, 1, feature, data, len) == (int)len &&
        hid_max_resolution(h->layout, r, data, len))
      hid_request(h->ep->dev, 9, feature, data, len);
  }
}
static void set_leds(hid_t* h) {
  if (!h->layout) {
    hid_request(h->ep->dev, 9, 0x200, &h->leds, 1);
    return;
  }
  for (unsigned r = 0; r < h->layout->ids; ++r) {
    hid_id_t* id = &h->layout->reports[r];
    size_t bytes = (id->output_bits + 7) / 8;
    u8 out[65] = {0};
    if (!bytes || bytes > 64)
      continue;
    unsigned prefix = h->layout->numbered ? 1 : 0;
    out[0] = id->id;
    bool has_led = false;
    for (unsigned i = 0; i < h->layout->count; ++i) {
      hid_field_t* f = &h->layout->fields[i];
      if (!f->output || f->id != id->id)
        continue;
      has_led = true;
      if (h->leds & (1u << (f->usage - 1)))
        out[prefix + f->bit / 8] |= 1u << (f->bit % 8);
    }
    if (has_led)
      hid_request(h->ep->dev, 9, 0x200 | id->id, out, bytes + prefix);
  }
}

static void update_keys(hid_t* h, const u8 keys[32]) {
  /* Modifiers must be applied before translating newly pressed characters. */
  for (unsigned n = 0; n < 256; ++n) {
    unsigned usage = (224 + n) & 255, mask = 1u << (usage % 8);
    if (!((keys[usage / 8] ^ h->down[usage / 8]) & mask))
      continue;
    bool pressed = keys[usage / 8] & mask;
    key(h, usage, pressed);
    if (usage >= 224)
      continue;
    if (!pressed) {
      if (h->repeat == usage)
        h->repeat = 0;
    } else if (usage == 57 || usage == 71 || usage == 83) {
      h->leds ^= usage == 57 ? 2 : usage == 71 ? 4 : 1;
      set_leds(h);
    } else {
      h->repeat = usage;
      h->repeat_at = ns_from_boot() + 500000000ull;
    }
  }
  memcpy(h->down, keys, 32);
}

static void boot_keyboard(hid_t* h, const u8* p) {
  u8 keys[32] = {0};
  keys[28] = p[0];
  for (unsigned i = 2; i < 8; ++i) {
    if (p[i] && p[i] < 4)
      return;
    keys[p[i] / 8] |= 1u << (p[i] % 8);
  }
  update_keys(h, keys);
}
static void hid_input(usb_urb_t* urb, int actual) {
  hid_t* h = urb->context;
  const u8* p = h->packet;
  if (actual >= 0) {
    size_t n = actual;
    if (h->layout) {
      hid_sample_t sample;
      if (!hid_layout_read(h->layout, p, n, &sample))
        goto rearm;
      if (h->layout->keyboard)
        update_keys(h, sample.keys);
      if (sample.pointer) {
        h->buttons = sample.buttons;
        pointer_motion(h->source, sample.x, sample.y, sample.wheel, sample.pan, sample.buttons,
                          (sample.absolute_x ? MENIOS_POINTER_ABSOLUTE_X : 0) |
                              (sample.absolute_y ? MENIOS_POINTER_ABSOLUTE_Y : 0));
      }
    } else if (h->mouse && n >= 3) {
      h->buttons = p[0] & 7;
      pointer_motion(h->source, (int8_t)p[1], (int8_t)p[2], 0, 0, h->buttons, 0);
    } else if (!h->mouse && n >= 8)
      boot_keyboard(h, p);
  }
rearm:
  if (!h->ep->dev->disconnecting)
    usb_urb_submit(urb);
}
static void hid_poll(usbdev_t* dev) {
  hid_t* h = dev->data;
  if (h->repeat && (uint64_t)ns_from_boot() >= h->repeat_at) {
    key(h, h->repeat, true);
    h->repeat_at = ns_from_boot() + 33000000ull;
  }
}
static void hid_destroy(usbdev_t* dev) {
  hid_t* h = dev->data;
  update_keys(h, (u8[32]){0});
  if (h->buttons)
    pointer_motion(h->source, 0, 0, 0, 0, 0, 0);
  pointer_detach(h->source);
  free(h->layout);
  free(h);
}
static hid_layout_t* read_layout(usbdev_t* dev) {
  const u8* p = (const u8*)(dev->interface + 1);
  const u8* end = (const u8*)dev->configuration + dev->configuration->wTotalLength;
  while (end - p >= 2 && p[0] >= 2 && end - p >= p[0] && p[1] != 4) {
    if (p[1] == 0x21 && p[0] >= 9 && p[6] == 0x22) {
      unsigned len = p[7] | (p[8] << 8);
      if (!len || len > 4096)
        return NULL;
      u8* desc = malloc(len);
      hid_layout_t* layout = malloc(sizeof(*layout));
      dev_req_t req = {.bmRequestType = 0x81,
                       .bRequest = 6,
                       .wValue = 0x2200,
                       .wIndex = dev->interface->bInterfaceNumber,
                       .wLength = len};
      if (!desc || !layout || dev->controller->control(dev, IN, 8, &req, len, desc) != (int)len ||
          !hid_layout_parse(layout, desc, len)) {
        free(layout);
        layout = NULL;
      }
      free(desc);
      return layout;
    }
    p += p[0];
  }
  return NULL;
}
void usb_hid_init(usbdev_t* dev) {
  unsigned protocol = dev->interface->bInterfaceProtocol;
  bool boot = dev->interface->bInterfaceSubClass == 1 && (protocol == 1 || protocol == 2);
  for (int i = 1; i < dev->num_endp; ++i) {
    endpoint_t* ep = &dev->endpoints[i];
    if (ep->type != INTERRUPT || ep->direction != IN || ep->maxpacketsize > sizeof(((hid_t*)0)->packet))
      continue;
    hid_t* h = calloc(1, sizeof(*h));
    if (!h)
      return;
    h->ep = ep;
    h->layout = read_layout(dev);
    if (h->layout && boot && hid_request(dev, 11, 1, NULL, 0) < 0) {
      free(h->layout);
      h->layout = NULL;
    }
    int size = ep->maxpacketsize;
    if (h->layout)
      h->mouse = h->layout->pointer;
    else {
      h->mouse = protocol == 2;
      size = h->mouse ? 3 : 8;
      if (!boot || ep->maxpacketsize < size || hid_request(dev, 11, 0, NULL, 0) < 0) {
        free(h);
        return;
      }
    }
    h->urb = (usb_urb_t){
        .ep = ep, .data = h->packet, .size = ep->maxpacketsize, .complete = hid_input, .context = h};
    if (h->mouse) {
      menios_pointer_device_t info = {.transport = MENIOS_POINTER_USB};
      usb_product_name(dev, info.name);
      if (h->layout) {
        set_wheel_resolution(h);
        info.min_x = h->layout->min_x;
        info.max_x = h->layout->max_x;
        info.min_y = h->layout->min_y;
        info.max_y = h->layout->max_y;
      }
      h->source = pointer_attach(&info);
    }
    if ((h->mouse && !h->source) || usb_urb_submit(&h->urb)) {
      pointer_detach(h->source);
      free(h->layout);
      free(h);
      return;
    }
    dev->data = h;
    dev->poll = hid_poll;
    dev->destroy = hid_destroy;
    serial_printf("usb: %s %s ready\n", h->layout ? "report" : "boot", h->mouse ? "mouse" : "keyboard");
    return;
  }
}
