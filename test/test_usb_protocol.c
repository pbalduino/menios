#include "unity.h"
#include "../vendor/libpayload-usb/usb.c"
#define usb_msc_init tested_storage_init
#include "../src/kernel/drivers/usb/storage.c"
#undef usb_msc_init
void usb_msc_init(usbdev_t* dev) { (void)dev; }
#undef malloc
#undef calloc
#undef free
void* usb_heap_alloc(size_t n, size_t s) { return calloc(n, s); }
void usb_alloc_free(void* p) { free(p); }
void usb_hid_init(usbdev_t* dev) { (void)dev; }
void usb_hub_init(usbdev_t* dev) { (void)dev; }
void setUp(void) {}
void tearDown(void) {}

/* Two independently bindable functions with an inactive alternate setting. */
static void configuration_tree(void) {
  u8 bytes[] = {9, 2,    57, 0, 2, 1, 0, 0x80, 50,   9, 4, 0, 0, 1, 3, 1, 1,  0,    7,
                5, 0x81, 3,  8, 0, 8, 9, 4,    0,    1, 1, 3, 1, 1, 0, 7, 5,  0x81, 3,
                8, 0,    8,  9, 4, 1, 0, 1,    0xff, 0, 0, 0, 7, 5, 2, 2, 64, 0,    0};
  usbdev_t d = {.configuration = (void*)bytes};
  TEST_ASSERT_TRUE(parse_interfaces(&d));
  TEST_ASSERT_TRUE(d.init == usb_hid_init);
  TEST_ASSERT_EQUAL_UINT(0x81, d.endpoints[1].endpoint);
  TEST_ASSERT_NOT_NULL(d.next_interface);
  TEST_ASSERT_TRUE(d.next_interface->init == usb_generic_init);
  TEST_ASSERT_EQUAL_UINT(2, d.next_interface->endpoints[1].endpoint);
  free_interfaces(&d);
  d.interface = NULL;
  bytes[sizeof(bytes) - 5] = 0x81;
  TEST_ASSERT_FALSE(parse_interfaces(&d));
  free_interfaces(&d);
  d.interface = NULL;
  bytes[sizeof(bytes) - 7] = 0;
  TEST_ASSERT_FALSE(parse_interfaces(&d));
  free_interfaces(&d);
}
static unsigned configuration_requests;
static int apply_interface(usbdev_t* dev, direction_t dir, int size, void* request, int len, u8* data) {
  (void)dev;
  (void)dir;
  (void)size;
  (void)len;
  (void)data;
  dev_req_t* setup = request;
  TEST_ASSERT_EQUAL_UINT(configuration_requests ? SET_INTERFACE : SET_CONFIGURATION, setup->bRequest);
  if (configuration_requests) {
    TEST_ASSERT_EQUAL_UINT(2, setup->wIndex);
    TEST_ASSERT_EQUAL_UINT(1, setup->wValue);
  }
  ++configuration_requests;
  return 0;
}
static void idle_default_interface(void) {
  u8 bytes[] = {9, 2, 34, 0, 1, 1, 0, 0x80, 50, 9, 4, 2, 0,    0, 3, 0, 0,
                0, 9, 4,  2, 1, 1, 3, 0,    0,  0, 7, 5, 0x82, 3, 8, 0, 4};
  hci_t host = {.control = apply_interface};
  usbdev_t d = {.controller = &host, .configuration = (void*)bytes};
  TEST_ASSERT_TRUE(parse_interfaces(&d));
  TEST_ASSERT_EQUAL_UINT(1, d.interface->bAlternateSetting);
  TEST_ASSERT_TRUE(activate_configuration(&d));
  TEST_ASSERT_EQUAL_UINT(2, configuration_requests);
}
static struct cbw sent;
static unsigned resets, halts, csw_reads;
static bool mismatched, stall_once;
static unsigned status;
static int mock_bulk(endpoint_t* ep, int size, u8* data, int finalize) {
  (void)finalize;
  if (ep->direction == OUT) {
    memcpy(&sent, data, sizeof(sent));
    return size;
  }
  ++csw_reads;
  if (stall_once && csw_reads == 1)
    return -1;
  struct csw reply = {.signature = 0x53425355, .tag = sent.tag + mismatched, .status = status};
  memcpy(data, &reply, sizeof(reply));
  return sizeof(reply);
}
static int mock_control(usbdev_t* d, direction_t dir, int bytes, void* setup, int len, u8* data) {
  (void)d;
  (void)dir;
  (void)bytes;
  (void)len;
  (void)data;
  dev_req_t* req = setup;
  if (req->bRequest == 0xff)
    ++resets;
  if (req->bRequest == CLEAR_FEATURE)
    ++halts;
  return 0;
}
static void transport_recovery(void) {
  hci_t h = {.bulk = mock_bulk, .control = mock_control};
  interface_descriptor_t interface = {.bInterfaceNumber = 3};
  usbdev_t d = {.controller = &h, .interface = &interface};
  endpoint_t in = {.dev = &d, .endpoint = 0x81, .direction = IN},
             out = {.dev = &d, .endpoint = 2, .direction = OUT};
  storage_t s = {.dev = &d, .in = &in, .out = &out};
  const u8 cdb[6] = {0};
  stall_once = true;
  TEST_ASSERT_EQUAL_INT(0, command(&s, 1, cdb, 6, NULL, 0, true));
  TEST_ASSERT_EQUAL_UINT(1, sent.lun);
  TEST_ASSERT_EQUAL_UINT(1, halts);
  TEST_ASSERT_EQUAL_UINT(2, csw_reads);
  status = 1;
  TEST_ASSERT_EQUAL_INT(1, command(&s, 1, cdb, 6, NULL, 0, true));
  TEST_ASSERT_EQUAL_UINT(0, resets);
  mismatched = true;
  TEST_ASSERT_EQUAL_INT(-1, command(&s, 1, cdb, 6, NULL, 0, true));
  TEST_ASSERT_EQUAL_UINT(1, resets);
  TEST_ASSERT_EQUAL_UINT(3, halts);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(configuration_tree);
  RUN_TEST(idle_default_interface);
  RUN_TEST(transport_recovery);
  return UNITY_END();
}
