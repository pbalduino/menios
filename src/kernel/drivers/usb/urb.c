#include <errno.h>
#include <kernel/tsc.h>
#include <usb/urb.h>

static void complete(endpoint_t* ep, usb_urb_t* u, int status) {
  usb_urb_t** link = &ep->requests;
  while (*link && *link != u)
    link = &(*link)->next;
  if (!*link)
    return;
  *link = u->next;
  u->next = NULL;
  u->pending = false;
  u->complete(u, status);
}

int usb_urb_submit(usb_urb_t* u) {
  if (!u || !u->ep || !u->ep->dev || !u->complete)
    return -EINVAL;
  endpoint_t* ep = u->ep;
  if (ep->dev->disconnecting)
    return -ENODEV;
  if (u->pending)
    return -EBUSY;
  if (ep->type == ISOCHRONOUS || (ep->type == INTERRUPT && ep->direction != IN))
    return -EOPNOTSUPP;
  if (ep->type == CONTROL && u->setup.wLength != u->size)
    return -EINVAL;
  if (u->size > 65528 || (ep->type == INTERRUPT && (!u->size || u->size > ep->maxpacketsize)))
    return -EINVAL;
  if (u->segment_count) {
    if (!u->segments || u->data || u->segment_count > 128)
      return -EINVAL;
    unsigned remaining = u->size;
    for (unsigned i = 0; i < u->segment_count; ++i) {
      const usb_segment_t* part = &u->segments[i];
      if (!part->base || !part->length || part->length > remaining)
        return -EINVAL;
      remaining -= part->length;
    }
    if (remaining)
      return -EINVAL;
  } else if (u->size && !u->data)
    return -EINVAL;
  if (ep->type == INTERRUPT && !ep->intr_queue) {
    unsigned period = 1u << (ep->interval > 3 ? ep->interval - 3 : 0);
    ep->intr_queue =
        ep->dev->controller->create_intr_queue(ep, ep->maxpacketsize, 8, MIN(period, 1024u));
    if (!ep->intr_queue)
      return -ENOMEM;
  }
  u->deadline_ns = u->timeout_ms ? (uint64_t)ns_from_boot() + u->timeout_ms * 1000000ull : 0;
  usb_urb_t** tail = &ep->requests;
  while (*tail)
    tail = &(*tail)->next;
  *tail = u;
  u->next = NULL;
  u->pending = true;
  return 0;
}
void usb_urb_cancel(usb_urb_t* u) {
  if (u && u->pending)
    complete(u->ep, u, -EINTR);
}
void usb_urb_disconnect(usbdev_t* dev) {
  dev->disconnecting = true;
  for (int i = 0; i < dev->num_endp; ++i) {
    endpoint_t* ep = &dev->endpoints[i];
    while (ep->requests)
      complete(ep, ep->requests, -ENODEV);
    if (ep->intr_queue) {
      dev->controller->destroy_intr_queue(ep, ep->intr_queue);
      ep->intr_queue = NULL;
    }
  }
}
static void copy_segments(usb_urb_t* request, u8* buffer, unsigned size, bool scatter) {
  for (unsigned i = 0; i < request->segment_count && size; ++i) {
    const usb_segment_t* part = &request->segments[i];
    unsigned n = MIN(size, part->length);
    if (scatter)
      memcpy(part->base, buffer, n);
    else
      memcpy(buffer, part->base, n);
    buffer += n;
    size -= n;
  }
}
void usb_urb_service(usbdev_t* dev) {
  for (int i = 0; i < dev->num_endp; ++i) {
    endpoint_t* ep = &dev->endpoints[i];
    usb_urb_t* u = ep->requests;
    if (!u)
      continue;
    uint64_t now = ns_from_boot();
    int rc;
    usb_urb_t* expired = u;
    while (expired && (!expired->deadline_ns || now < expired->deadline_ns))
      expired = expired->next;
    if (expired) {
      complete(ep, expired, -ETIMEDOUT);
      continue;
    }
    if (ep->type == INTERRUPT) {
      size_t actual = 0;
      u8* data = dev->controller->poll_intr_queue(ep->intr_queue, &actual);
      if (!data)
        continue;
      if (actual > u->size)
        rc = -EMSGSIZE;
      else {
        if (u->segment_count)
          copy_segments(u, data, actual, true);
        else
          memcpy(u->data, data, actual);
        rc = actual;
      }
    } else {
      bool input = ep->type == CONTROL ? !!(u->setup.bmRequestType & 128) : ep->direction == IN;
      u8* buf = u->data;
      if (u->segment_count) {
        buf = malloc(u->size);
        if (!buf) {
          complete(ep, u, -ENOMEM);
          continue;
        }
        if (!input)
          copy_segments(u, buf, u->size, false);
      }
      if (ep->type == CONTROL)
        rc = dev->controller->control(dev, u->setup.bmRequestType & 128 ? IN : OUT, sizeof(u->setup),
                                      &u->setup, u->size, buf);
      else {
        unsigned us = USB_MAX_PROCESSING_TIME_US;
        if (u->deadline_ns)
          us = MIN((u->deadline_ns - now + 999) / 1000, INT32_MAX);
        rc = dev->controller->bulk_timeout(ep, u->size, buf, us);
      }
      if (rc == USB_TIMEOUT || (u->deadline_ns && (uint64_t)ns_from_boot() > u->deadline_ns))
        rc = -ETIMEDOUT;
      else if (rc < 0 || (unsigned)rc > u->size)
        rc = -EIO;
      if (u->segment_count) {
        if (input && rc > 0)
          copy_segments(u, buf, rc, true);
        free(buf);
      }
    }
    complete(ep, u, rc);
  }
}
