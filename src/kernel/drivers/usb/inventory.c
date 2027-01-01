#include <kernel/hw.h>
#include <kernel/console.h>
#include <string.h>
#include "inventory.h"

static int string_descriptor(usbdev_t* dev, unsigned index, unsigned language, u8 data[255]) {
  dev_req_t request = {.bmRequestType = 0x80,
                       .bRequest = 6,
                       .wValue = 0x300 | index,
                       .wIndex = language,
                       .wLength = 255};
  int n = dev->controller->control(dev, IN, sizeof(request), &request, 255, data);
  if (n < 2 || data[1] != 3 || data[0] > n || (data[0] & 1))
    return 0;
  return data[0];
}
static unsigned word(const u8* p) { return p[0] | (p[1] << 8); }

static void read_name(usbdev_t* dev, unsigned index, unsigned lang, char out[100]) {
  out[0] = 0;
  if (!index || !lang)
    return;
  u8 data[255];
  int n = string_descriptor(dev, index, lang, data);
  size_t used = 0;
  for (int i = 2; i < n && used + 4 < 100; i += 2) {
    uint32_t cp = word(data + i);
    if (cp >= 0xd800 && cp <= 0xdbff && i + 3 < n) {
      unsigned low = word(data + i + 2);
      if (low >= 0xdc00 && low <= 0xdfff) {
        cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
        i += 2;
      }
    }
    if (cp < 32 || (cp >= 0xd800 && cp <= 0xdfff))
      cp = 0xfffd;
    used += utf8_encode(cp, out + used);
  }
  out[used] = 0;
}
static unsigned device_language(usbdev_t* dev) {
  u8 languages[255];
  return string_descriptor(dev, 0, 0, languages) >= 4 ? word(languages + 2) : 0;
}

void usb_product_name(usbdev_t* dev, char out[100]) {
  read_name(dev, dev->descriptor->iProduct, device_language(dev), out);
  if (!out[0])
    vprintk(out, "%04x:%04x", dev->descriptor->idVendor, dev->descriptor->idProduct);
}

static void usb_address(usbdev_t* dev, char out[32]) {
  vprintk(out, "%u-%d.%u", dev->controller->bus_number, dev->address, dev->interface->bInterfaceNumber);
}
void usb_device_publish(usbdev_t* dev) {
  char address[32], product[100], manufacturer[100], serial[100];
  unsigned lang = device_language(dev);
  read_name(dev, dev->descriptor->iProduct, lang, product);
  read_name(dev, dev->descriptor->iManufacturer, lang, manufacturer);
  read_name(dev, dev->descriptor->iSerialNumber, lang, serial);
  usb_address(dev, address);
  unsigned cls = dev->interface->bInterfaceClass;
  hardware_binding_t binding = {0};
  if (dev->data && cls == 3)
    binding = (hardware_binding_t){"USB input device", "usb-hid", 0};
  if (dev->data && cls == 8)
    binding = (hardware_binding_t){"USB mass storage", "usb-storage", 0};
  if (dev->data && cls == 9)
    binding = (hardware_binding_t){"USB hub", "usb-hub", 0};
  hardware_publish(
      "USB", address, binding,
      "id=%04x:%04x class=%02x interface=%u hub=%d port=%d manufacturer=%s product=%s serial=%s",
      dev->descriptor->idVendor, dev->descriptor->idProduct, cls, dev->interface->bInterfaceNumber,
      dev->hub, dev->port, manufacturer, product, serial);
}
void usb_device_unpublish(usbdev_t* dev) {
  char address[32];
  usb_address(dev, address);
  hardware_remove("USB", address);
}
