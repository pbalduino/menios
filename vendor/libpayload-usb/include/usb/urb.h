#pragma once
#include <usb/usb.h>

/* Caller owns the buffer and request through completion. Class callbacks run
 * on the bus worker with the bus serialized and may re-submit the request. */
typedef struct {
  void* base;
  unsigned length;
} usb_segment_t;

/* Use either data or segments. All queue operations run under usb_bus_lock. */
typedef struct usb_urb {
  endpoint_t* ep;
  dev_req_t setup;
  void* data;
  const usb_segment_t* segments;
  unsigned segment_count;
  unsigned size, timeout_ms;
  void (*complete)(struct usb_urb*, int bytes_or_errno);
  void* context;
  struct usb_urb* next;
  uint64_t deadline_ns;
  bool pending;
} usb_urb_t;

int usb_urb_submit(usb_urb_t* request);
void usb_urb_cancel(usb_urb_t* request);
void usb_urb_service(usbdev_t* device);
void usb_urb_disconnect(usbdev_t* device);
