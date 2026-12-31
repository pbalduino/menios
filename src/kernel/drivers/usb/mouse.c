#include <errno.h>
#include <kernel/file.h>
#include <kernel/poll.h>
#include <kernel/fs/devfs/devfs.h>
#include <kernel/spinlock.h>
#include <kernel/tsc.h>
#include <menios/pointer.h>
#include <kernel/heap.h>

static spinlock_t lock;
static file_t* open_files;
static menios_pointer_event_t events[64];
static unsigned head, count;

static int32_t accelerate(int32_t delta, const menios_pointer_acceleration_t* settings) {
  int64_t magnitude = delta < 0 ? -(int64_t)delta : delta;
  if (magnitude <= settings->threshold || settings->gain == 1)
    return delta;
  magnitude = settings->threshold + (magnitude - settings->threshold) * settings->gain;
  if (delta < 0)
    return magnitude >= -(int64_t)INT32_MIN ? INT32_MIN : -(int32_t)magnitude;
  return magnitude > INT32_MAX ? INT32_MAX : (int32_t)magnitude;
}
static int pointer_ioctl(file_t* file, unsigned long request, void* arg) {
  if (request != MENIOS_POINTER_SET_ACCEL)
    return -ENOTTY;
  menios_pointer_acceleration_t* settings = arg;
  if (!settings || !settings->gain || settings->gain > 16)
    return -EINVAL;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  *(menios_pointer_acceleration_t*)file->private_data = *settings;
  spinlock_unlock_irqrestore(&lock, flags);
  return 0;
}
static int64_t pointer_read(file_t* file, void* buf, size_t len) {
  if (!len)
    return 0;
  if (len < sizeof(events[0]))
    return -EINVAL;
  unsigned n = 0;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  while (count && len >= sizeof(events[0])) {
    menios_pointer_event_t event = events[head];
    if (!(event.flags & MENIOS_POINTER_ABSOLUTE_X))
      event.x = accelerate(event.x, file->private_data);
    if (!(event.flags & MENIOS_POINTER_ABSOLUTE_Y))
      event.y = accelerate(event.y, file->private_data);
    ((menios_pointer_event_t*)buf)[n++] = event;
    head = (head + 1) % 64;
    --count;
    len -= sizeof(events[0]);
  }
  spinlock_unlock_irqrestore(&lock, flags);
  return n ? (int64_t)(n * sizeof(events[0])) : -EAGAIN;
}
static short pointer_poll(file_t* file) {
  (void)file;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  short ready = count ? POLLIN : 0;
  spinlock_unlock_irqrestore(&lock, flags);
  return ready;
}
static int pointer_close(file_t* file) {
  uint64_t flags = spinlock_lock_irqsave(&lock);
  poll_device_remove(&open_files, file);
  spinlock_unlock_irqrestore(&lock, flags);
  kfree(file->private_data);
  return 0;
}
static const file_ops_t ops = {
    .read = pointer_read, .poll = pointer_poll, .close = pointer_close, .ioctl = pointer_ioctl};
static int pointer_open(char_device_t* device, int flags, file_t** out) {
  (void)flags;
  (void)device;
  menios_pointer_acceleration_t* settings = kcalloc(1, sizeof(*settings));
  if (!settings)
    return -ENOMEM;
  settings->gain = 1;
  *out = file_create(&ops, settings, FILE_MODE_READ);
  if (!*out) {
    kfree(settings);
    return -ENOMEM;
  }
  uint64_t saved = spinlock_lock_irqsave(&lock);
  poll_device_add(&open_files, *out);
  spinlock_unlock_irqrestore(&lock, saved);
  return 0;
}
void usb_mouse_register(void) {
  static char_device_t mouse = {
      .name = "mouse0", .open = pointer_open, .access_mode = FILE_MODE_READ, .minor_count = 1};
  if (!mouse.dev)
    char_device_register(&mouse);
}
void usb_pointer_event(int x, int y, int wheel, int pan, unsigned buttons, unsigned event_flags) {
  menios_pointer_event_t ev = {.time_ns = ns_from_boot(),
                               .x = x,
                               .y = y,
                               .wheel = wheel,
                               .horizontal = pan,
                               .buttons = buttons,
                               .flags = event_flags};
  uint64_t flags = spinlock_lock_irqsave(&lock);
  if (count == 64) {
    head = (head + 1) % 64;
    --count;
  }
  events[(head + count++) % 64] = ev;
  poll_device_notify(open_files, POLLIN);
  spinlock_unlock_irqrestore(&lock, flags);
}
