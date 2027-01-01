#include <errno.h>
#include <kernel/file.h>
#include <kernel/poll.h>
#include <kernel/fs/devfs/devfs.h>
#include <kernel/spinlock.h>
#include <kernel/tsc.h>
#include <kernel/serial.h>
#include <kernel/drivers/input/pointer.h>
#include <kernel/user_buffer.h>
#include <kernel/heap.h>

static spinlock_t lock;
static file_t* open_files;
#define POINTER_HISTORY 64
struct pointer_source {
  unsigned buttons;
  menios_pointer_device_t info;
  pointer_source_t* next;
};
typedef struct {
  menios_pointer_acceleration_t acceleration;
  uint64_t next;
  bool tagged;
} pointer_reader_t;

static pointer_source_t* sources;
static uint32_t last_id;
static menios_pointer_record_t history[POINTER_HISTORY];
static uint64_t produced, legacy_next;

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
  pointer_reader_t* reader = file->private_data;
  if (request == MENIOS_POINTER_NEXT) {
    menios_pointer_device_t device;
    if (!user_buffer_in(&device, arg, sizeof(device)))
      return -EFAULT;
    uint32_t after = device.id;
    device.id = 0;
    uint64_t flags = spinlock_lock_irqsave(&lock);
    for (pointer_source_t* s = sources; s; s = s->next)
      if (s->info.id > after && (!device.id || s->info.id < device.id))
        device = s->info;
    spinlock_unlock_irqrestore(&lock, flags);
    if (!device.id)
      return -ENOENT;
    return user_buffer_out(arg, &device, sizeof(device)) ? 0 : -EFAULT;
  }
  if (request == MENIOS_POINTER_SUBSCRIBE) {
    uint64_t flags = spinlock_lock_irqsave(&lock);
    reader->tagged = true;
    reader->next = produced;
    spinlock_unlock_irqrestore(&lock, flags);
    return 0;
  }
  if (request != MENIOS_POINTER_SET_ACCEL)
    return -ENOTTY;
  menios_pointer_acceleration_t settings;
  if (!user_buffer_in(&settings, arg, sizeof(settings)))
    return -EFAULT;
  if (!settings.gain || settings.gain > 16)
    return -EINVAL;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  reader->acceleration = settings;
  spinlock_unlock_irqrestore(&lock, flags);
  return 0;
}

/* Called under lock. Legacy readers share pending motion, including motion
 * before open. Subscribers each have a cursor and also see topology changes. */
static bool ready(pointer_reader_t* reader) {
  if (reader->tagged)
    return reader->next != produced;
  if (produced - legacy_next > POINTER_HISTORY)
    legacy_next = produced - POINTER_HISTORY;
  while (legacy_next < produced) {
    const menios_pointer_record_t* r = &history[legacy_next % POINTER_HISTORY];
    if (r->kind == MENIOS_POINTER_MOTION || (r->kind == MENIOS_POINTER_REMOVED && r->event.buttons))
      break;
    ++legacy_next;
  }
  return legacy_next < produced;
}

static int64_t pointer_read(file_t* file, void* buf, size_t len) {
  if (!len)
    return 0;
  pointer_reader_t* reader = file->private_data;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  size_t size = reader->tagged ? sizeof(history[0]) : sizeof(history[0].event);
  size_t used = 0;
  while (len - used >= size && ready(reader)) {
    uint64_t* cursor = reader->tagged ? &reader->next : &legacy_next;
    menios_pointer_record_t record;
    if (produced - *cursor > POINTER_HISTORY) {
      *cursor = produced - POINTER_HISTORY;
      record = (menios_pointer_record_t){.kind = MENIOS_POINTER_RESYNC, .event.time_ns = ns_from_boot()};
    } else {
      record = history[(*cursor)++ % POINTER_HISTORY];
    }
    if (!reader->tagged && record.kind == MENIOS_POINTER_REMOVED) record.event.buttons = 0;
    if (!(record.event.flags & MENIOS_POINTER_ABSOLUTE_X))
      record.event.x = accelerate(record.event.x, &reader->acceleration);
    if (!(record.event.flags & MENIOS_POINTER_ABSOLUTE_Y))
      record.event.y = accelerate(record.event.y, &reader->acceleration);
    memcpy((char*)buf + used, &record, size);
    used += size;
  }
  spinlock_unlock_irqrestore(&lock, flags);
  return used ? (int64_t)used : (len < size ? -EINVAL : -EAGAIN);
}
static short pointer_poll(file_t* file) {
  uint64_t flags = spinlock_lock_irqsave(&lock);
  short events = ready(file->private_data) ? POLLIN : 0;
  spinlock_unlock_irqrestore(&lock, flags);
  return events;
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
  pointer_reader_t* settings = kcalloc(1, sizeof(*settings));
  if (!settings)
    return -ENOMEM;
  settings->acceleration.gain = 1;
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
void pointer_initialize(void) {
  static char_device_t mouse = {
      .name = "mouse0", .open = pointer_open, .access_mode = FILE_MODE_READ, .minor_count = 1};
  if (char_device_register(&mouse) < 0)
    serial_printf("pointer: unable to register /dev/mouse0\n");
}

static void publish(pointer_source_t* source, unsigned kind, menios_pointer_event_t event) {
  history[produced++ % POINTER_HISTORY] = (menios_pointer_record_t){
      .id = source->info.id, .kind = kind, .event = event};
  poll_device_notify(open_files, POLLIN);
}

pointer_source_t* pointer_attach(const menios_pointer_device_t* info) {
  pointer_source_t* source = kmalloc(sizeof(*source));
  if (!source)
    return NULL;
  source->buttons = 0;
  source->info = *info;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  if (last_id == UINT32_MAX) {
    spinlock_unlock_irqrestore(&lock, flags);
    kfree(source);
    return NULL;
  }
  source->info.id = ++last_id;
  source->next = sources;
  sources = source;
  publish(source, MENIOS_POINTER_ADDED, (menios_pointer_event_t){.time_ns = ns_from_boot()});
  spinlock_unlock_irqrestore(&lock, flags);
  return source;
}

void pointer_detach(pointer_source_t* source) {
  if (!source)
    return;
  uint64_t flags = spinlock_lock_irqsave(&lock);
  pointer_source_t** link = &sources;
  while (*link && *link != source)
    link = &(*link)->next;
  if (*link) {
    *link = source->next;
    publish(source, MENIOS_POINTER_REMOVED, (menios_pointer_event_t){.time_ns = ns_from_boot(), .buttons = source->buttons});
  }
  spinlock_unlock_irqrestore(&lock, flags);
  kfree(source);
}

void pointer_motion(pointer_source_t* source, int x, int y, int wheel, int pan,
                    unsigned buttons, unsigned flags) {
  if (!source)
    return;
  menios_pointer_event_t event = {.time_ns = ns_from_boot(), .x = x, .y = y, .wheel = wheel,
      .horizontal = pan, .buttons = buttons, .flags = flags};
  uint64_t saved = spinlock_lock_irqsave(&lock);
  source->buttons = buttons;
  publish(source, MENIOS_POINTER_MOTION, event);
  spinlock_unlock_irqrestore(&lock, saved);
}
