#include "unity.h"
#include "../src/kernel/drivers/usb/report.h"
#include <errno.h>
#include <usb/urb.h>
#include <kernel/tsc.h>

#undef calloc
#undef free
void* usb_heap_alloc(size_t count, size_t size) { return calloc(count, size); }
void usb_alloc_free(void* p) { free(p); }
static uint64_t clock_ns;
useconds_t ns_from_boot(void) { return clock_ns; }
static int last, done;
static void record(usb_urb_t* u, int result) {
  (void)u;
  last = result;
  ++done;
}
static int send(endpoint_t* ep, int n, u8* p, int timeout) {
  (void)ep;
  (void)p;
  TEST_ASSERT_TRUE(timeout > 0);
  return n;
}
static int control(usbdev_t* dev, direction_t dir, int len, void* setup, int n, u8* p) {
  (void)dev;
  (void)setup;
  TEST_ASSERT_EQUAL_UINT(IN, dir);
  TEST_ASSERT_EQUAL_UINT(8, len);
  memset(p, 42, n);
  return n;
}
void setUp(void) { clock_ns = done = last = 0; }
void tearDown(void) {}

static void request_lifecycle(void) {
  hci_t hc = {.bulk_timeout = send, .control = control};
  usbdev_t dev = {.controller = &hc, .num_endp = 2};
  endpoint_t* ep = dev.endpoints + 1;
  *ep = (endpoint_t){.dev = &dev, .type = BULK, .direction = OUT};
  u8 buf[8];
  usb_urb_t a = {.ep = ep, .complete = record, .data = buf, .size = 8}, b = a;
  TEST_ASSERT_EQUAL_INT(0, usb_urb_submit(&a));
  TEST_ASSERT_EQUAL_INT(-EBUSY, usb_urb_submit(&a));
  TEST_ASSERT_EQUAL_INT(0, usb_urb_submit(&b));
  usb_urb_cancel(&a);
  TEST_ASSERT_EQUAL_INT(-EINTR, last);
  usb_urb_service(&dev);
  TEST_ASSERT_EQUAL_INT(8, last);
  TEST_ASSERT_EQUAL_UINT(2, done);
  a.timeout_ms = 2;
  TEST_ASSERT_EQUAL_INT(0, usb_urb_submit(&a));
  clock_ns += 2000000;
  usb_urb_service(&dev);
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, last);
  ep->type = CONTROL;
  a.setup = (dev_req_t){.bmRequestType = 0x80, .wLength = 8};
  TEST_ASSERT_EQUAL_INT(0, usb_urb_submit(&a));
  usb_urb_service(&dev);
  TEST_ASSERT_EQUAL_INT(42, buf[7]);
  TEST_ASSERT_EQUAL_INT(0, usb_urb_submit(&a));
  usb_urb_disconnect(&dev);
  TEST_ASSERT_EQUAL_INT(-ENODEV, last);
  TEST_ASSERT_EQUAL_UINT(5, done);
  TEST_ASSERT_EQUAL_INT(-ENODEV, usb_urb_submit(&a));
}

static void segmented_transfer(void) {
  hci_t host = {.control = control};
  usbdev_t device = {.controller = &host, .num_endp = 1};
  endpoint_t* ep = device.endpoints;
  *ep = (endpoint_t){.dev = &device, .type = CONTROL};
  u8 a[3] = {0}, b[5] = {0};
  usb_segment_t parts[] = {{a, sizeof(a)}, {b, sizeof(b)}};
  usb_urb_t request = {.ep = ep,
                       .segments = parts,
                       .segment_count = 2,
                       .size = 8,
                       .complete = record,
                       .setup = {.bmRequestType = 128, .wLength = 8}};
  TEST_ASSERT_EQUAL_INT(0, usb_urb_submit(&request));
  usb_urb_service(&device);
  TEST_ASSERT_EQUAL_INT(8, last);
  TEST_ASSERT_EQUAL_UINT(42, a[2]);
  TEST_ASSERT_EQUAL_UINT(42, b[4]);
  --parts[1].length;
  TEST_ASSERT_EQUAL_INT(-EINVAL, usb_urb_submit(&request));
}
static void numbered_reports(void) {
  static const u8 descriptor[] = {0x05, 7,    0x85, 1,    0x19, 4,    0x29, 11,   0x75, 1,    0x95,
                                  8,    0x81, 2,    0x05, 1,    0x85, 2,    0x09, 0x30, 0x09, 0x31,
                                  0x09, 0x38, 0x15, 0x81, 0x75, 8,    0x95, 3,    0x81, 6};
  hid_layout_t layout;
  hid_sample_t s;
  TEST_ASSERT_TRUE(hid_layout_parse(&layout, descriptor, sizeof(descriptor)));
  TEST_ASSERT_TRUE(hid_layout_read(&layout, (u8[]){1, 5}, 2, &s));
  TEST_ASSERT_EQUAL_UINT(0x50, s.keys[0]);
  TEST_ASSERT_FALSE(hid_layout_read(&layout, (u8[]){2, 0}, 2, &s));
  TEST_ASSERT_TRUE(hid_layout_read(&layout, (u8[]){2, 5, 253, 255}, 4, &s));
  TEST_ASSERT_EQUAL_UINT(0x50, s.keys[0]);
  TEST_ASSERT_EQUAL_INT(5, s.x);
  TEST_ASSERT_EQUAL_INT(-3, s.y);
  TEST_ASSERT_EQUAL_INT(-1, s.wheel);
  TEST_ASSERT_FALSE(hid_layout_parse(&layout, descriptor, sizeof(descriptor) - 1));
  TEST_ASSERT_FALSE(hid_layout_parse(&layout, (u8[]){0xb4}, 1));
}
static void absolute_reports(void) {
  static const u8 descriptor[] = {0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x15, 0, 0x26, 0xff, 0x7f, 0x75, 16, 0x95, 2, 0x81, 2};
  hid_layout_t layout;
  hid_sample_t sample;
  TEST_ASSERT_TRUE(hid_layout_parse(&layout, descriptor, sizeof(descriptor)));
  TEST_ASSERT_TRUE(hid_layout_read(&layout, (u8[]){0xff, 0x7f, 0x12, 0x34}, 4, &sample));
  TEST_ASSERT_EQUAL_INT(32767, layout.max_x);
  TEST_ASSERT_EQUAL_INT(32767, layout.max_y);
  TEST_ASSERT_TRUE(sample.absolute_x && sample.absolute_y);
  TEST_ASSERT_EQUAL_INT(32767, sample.x);
  TEST_ASSERT_EQUAL_INT(0x3412, sample.y);
}
static void extended_mouse_report(void) {
  /* Three vendor feature bits, a two-bit wheel resolution selector and padding.
   * Input has button 8 and a signed 16-bit wheel (counts beyond boot format). */
  const u8 desc[] = {0x85, 6, 0x75, 64, 0x95, 1, 0xb1, 1,
      0x05, 1, 0x85, 7, 0x75, 3, 0x95, 1, 0xb1, 1,
      0x09, 0x48, 0x15, 0, 0x25, 3, 0x75, 2, 0xb1, 2, 0x75, 3, 0xb1, 1,
      0x05, 9, 0x19, 1, 0x29, 8, 0x75, 1, 0x95, 8, 0x81, 2,
      0x05, 1, 0x09, 0x38, 0x16, 0, 0x80, 0x75, 16, 0x95, 1, 0x81, 6};
  hid_layout_t layout;
  TEST_ASSERT_TRUE(hid_layout_parse(&layout, desc, sizeof(desc)));
  u8 feature[] = {7, 0xa5};
  TEST_ASSERT_TRUE(hid_max_resolution(&layout, &layout.features[1], feature, sizeof(feature)));
  TEST_ASSERT_EQUAL_UINT(0xbd, feature[1]);
  hid_sample_t sample;
  TEST_ASSERT_TRUE(hid_layout_read(&layout, (u8[]){7, 128, 0xfe, 0xfe}, 4, &sample));
  TEST_ASSERT_EQUAL_UINT(128, sample.buttons);
  TEST_ASSERT_EQUAL_INT(-258, sample.wheel);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(request_lifecycle);
  RUN_TEST(segmented_transfer);
  RUN_TEST(numbered_reports);
  RUN_TEST(absolute_reports);
  RUN_TEST(extended_mouse_report);
  return UNITY_END();
}
