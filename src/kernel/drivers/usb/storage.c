#include <kernel/block_device.h>
#include <kernel/block_cache.h>
#include <kernel/partition.h>
#include <kernel/console.h>
#include <usb/usb.h>

extern kmutex_t usb_bus_lock;
typedef struct medium medium_t;
typedef struct {
  usbdev_t* dev;
  endpoint_t *in, *out;
  uint32_t tag;
  medium_t* media[16];
} storage_t;
struct medium {
  block_device_t block;
  storage_t* storage;
  unsigned lun;
  medium_t *retired_next, *scan_next;
};
static unsigned disk_number;
static medium_t *retired, *discovered;

struct __packed cbw {
  uint32_t signature, tag, length;
  uint8_t flags, lun, cdb_len, cdb[16];
};
struct __packed csw {
  uint32_t signature, tag, residue;
  uint8_t status;
};
_Static_assert(sizeof(struct cbw) == 31 && sizeof(struct csw) == 13, "BOT wire sizes");

static int class_request(storage_t* s, bool in, int code, void* buf, int size) {
  dev_req_t req = {.bmRequestType = in ? 0xa1 : 0x21,
                   .bRequest = code,
                   .wIndex = s->dev->interface->bInterfaceNumber,
                   .wLength = size};
  return s->dev->controller->control(s->dev, in ? IN : OUT, sizeof(req), &req, size, buf);
}
static int bulk(endpoint_t* ep, void* buf, unsigned bytes) {
  return ep->dev->controller->bulk(ep, bytes, buf, 0);
}
/* Return 0 for success, 1 for SCSI CHECK CONDITION and -1 for transport failure. */
static int command(storage_t* s, unsigned lun, const u8* cdb, unsigned cdb_len, void* data,
                   unsigned len, bool in) {
  struct cbw cbw = {.signature = 0x43425355,
                    .tag = ++s->tag,
                    .length = len,
                    .flags = in ? 128 : 0,
                    .lun = lun,
                    .cdb_len = cdb_len};
  struct csw csw;
  memcpy(cbw.cdb, cdb, cdb_len);
  if (bulk(s->out, &cbw, sizeof(cbw)) == sizeof(cbw)) {
    int actual = len ? bulk(in ? s->in : s->out, data, len) : 0;
    if (actual < 0)
      clear_stall(in ? s->in : s->out);
    int bytes = bulk(s->in, &csw, sizeof(csw));
    if (bytes < 0 && !clear_stall(s->in))
      bytes = bulk(s->in, &csw, sizeof(csw));
    if (bytes == sizeof(csw) && csw.signature == 0x53425355 && csw.tag == cbw.tag &&
        csw.residue <= len) {
      if (csw.status == 1)
        return 1;
      if (!csw.status && actual == (int)len && !csw.residue)
        return 0;
    }
  }
  class_request(s, false, 0xff, NULL, 0);
  clear_stall(s->in);
  clear_stall(s->out);
  return -1;
}
static void put_be32(u8* p, uint32_t v) {
  p[0] = v >> 24;
  p[1] = v >> 16;
  p[2] = v >> 8;
  p[3] = v;
}
static uint32_t get_be32(const u8* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | (p[2] << 8) | p[3];
}
static bool disk_io(block_device_t* b, uint64_t lba, void* data, size_t count, bool in) {
  medium_t* m = b->driver_ctx;
  kmutex_lock(&usb_bus_lock);
  bool ok = m->storage && count <= b->block_count && lba <= b->block_count - count;
  while (count && ok) {
    unsigned n = MIN(count, 32768u / b->block_size);
    u8 cdb[16] = {0};
    bool wide = lba + n - 1 > UINT32_MAX;
    cdb[0] = wide ? (in ? 0x88 : 0x8a) : (in ? 0x28 : 0x2a);
    if (wide) {
      put_be32(cdb + 2, lba >> 32);
      put_be32(cdb + 6, lba);
      put_be32(cdb + 10, n);
    } else {
      put_be32(cdb + 2, lba);
      cdb[7] = n >> 8;
      cdb[8] = n;
    }
    unsigned bytes = n * b->block_size;
    ok = command(m->storage, m->lun, cdb, wide ? 16 : 10, data, bytes, in) == 0;
    count -= n;
    lba += n;
    data = (u8*)data + bytes;
  }
  kmutex_unlock(&usb_bus_lock);
  return ok;
}
static bool disk_read(block_device_t* b, uint64_t lba, void* p, size_t n) {
  return disk_io(b, lba, p, n, true);
}
static bool disk_write(block_device_t* b, uint64_t lba, const void* p, size_t n) {
  return disk_io(b, lba, (void*)p, n, false);
}
static bool disk_flush(block_device_t* b) {
  medium_t* m = b->driver_ctx;
  kmutex_lock(&usb_bus_lock);
  bool ok = m->storage &&
            !command(m->storage, m->lun, (u8[]){0x35, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 10, NULL, 0, false);
  kmutex_unlock(&usb_bus_lock);
  return ok;
}
static const block_device_ops_t disk_ops = {disk_read, disk_write, disk_flush};

static void release_medium(block_device_t* b) { free(b->driver_ctx); }

static void discover_lun(storage_t* s, unsigned lun) {
  u8 inquiry[36], cap[32], sense[18];
  if (command(s, lun, (u8[]){0x12, 0, 0, 0, 36, 0}, 6, inquiry, 36, true)) {
    serial_printf("usb-storage: LUN %u inquiry failed\n", lun);
    return;
  }
  for (unsigned tries = 0;; ++tries) {
    int status = command(s, lun, (u8[6]){0}, 6, NULL, 0, true);
    if (!status)
      break;
    if (status < 0 || tries == 5 || command(s, lun, (u8[]){3, 0, 0, 0, 18, 0}, 6, sense, 18, true))
      return;
    bool descriptor_format = (sense[0] & 0x7f) == 0x72 || (sense[0] & 0x7f) == 0x73;
    unsigned key = descriptor_format ? sense[1] & 15 : sense[2] & 15;
    unsigned asc = descriptor_format ? sense[2] : sense[12];
    unsigned qualifier = descriptor_format ? sense[3] : sense[13];
    serial_printf("usb-storage: LUN %u not ready, sense=%x/%x/%x\n", lun, key, asc, qualifier);
    if (key == 2 && asc == 4 && qualifier == 2) {
      if (command(s, lun, (u8[]){0x1b, 0, 0, 0, 1, 0}, 6, NULL, 0, false))
        return;
    } else if (key == 2 && asc == 0x3a) {
      return; /* empty removable drive */
    }
    mdelay(50);
  }
  if (command(s, lun, (u8[10]){0x25}, 10, cap, 8, true))
    return;
  uint64_t last = get_be32(cap);
  unsigned size = get_be32(cap + 4);
  if (last == UINT32_MAX) {
    u8 cdb[16] = {0x9e, 0x10, [13] = 32};
    if (command(s, lun, cdb, 16, cap, 32, true))
      return;
    last = ((uint64_t)get_be32(cap) << 32) | get_be32(cap + 4);
    size = get_be32(cap + 8);
  }
  if (!size || size > BCACHE_MAX_BLOCK_BYTES || (size & (size - 1)) || last == UINT64_MAX)
    return;
  u8 mode[4] = {0};
  bool read_only =
      !command(s, lun, (u8[]){0x1a, 8, 0x3f, 0, sizeof(mode), 0}, 6, mode, sizeof(mode), true) &&
      (mode[2] & 0x80);
  medium_t* m = calloc(1, sizeof(*m));
  if (!m)
    return;
  m->storage = s;
  m->lun = lun;
  m->block = (block_device_t){.read_only = read_only,
                              .release = release_medium,
                              .ops = &disk_ops,
                              .driver_ctx = m,
                              .block_count = last + 1,
                              .block_size = size};
  vprintk(m->block.name, "usb%u", disk_number++);
  if (!block_device_register(&m->block)) {
    free(m);
    return;
  }
  s->media[lun] = m;
  m->scan_next = discovered;
  discovered = m;
}
static void disconnect(usbdev_t* dev) {
  storage_t* s = dev->data;
  for (unsigned i = 0; i < 16; i++) {
    medium_t* m = s->media[i];
    if (!m)
      continue;
    __atomic_store_n(&m->block.removed, true, __ATOMIC_RELEASE);
    m->storage = NULL;
    m->retired_next = retired;
    retired = m;
  }
  free(s);
}
/* The cache may be waiting for I/O on this bus. Drain outside its mutex. */
void usb_storage_reap(void) {
  while (discovered) {
    medium_t* m = discovered;
    discovered = m->scan_next;
    partition_scan(&m->block);
  }
  while (retired) {
    medium_t* m = retired;
    retired = m->retired_next;
    for (block_device_t *b = block_device_first(), *next; b; b = next) {
      next = block_device_next(b);
      if (b->parent == &m->block)
        block_device_unregister(b);
    }
    block_device_unregister(&m->block);
  }
}
void usb_msc_init(usbdev_t* dev) {
  if (dev->interface->bInterfaceProtocol != 0x50)
    return;
  unsigned subclass = dev->interface->bInterfaceSubClass;
  if (subclass != 2 && subclass != 5 && subclass != 6)
    return;
  storage_t* s = calloc(1, sizeof(*s));
  if (!s)
    return;
  s->dev = dev;
  for (int i = 1; i < dev->num_endp; ++i) {
    endpoint_t* ep = &dev->endpoints[i];
    if (ep->type != BULK)
      continue;
    if (ep->direction == IN)
      s->in = ep;
    else
      s->out = ep;
  }
  if (!s->in || !s->out) {
    free(s);
    return;
  }
  dev->data = s;
  dev->destroy = disconnect;
  u8 last = 0;
  if (class_request(s, true, 0xfe, &last, 1) != 1)
    last = 0;
  serial_printf("usb-storage: probing %u LUNs\n", (unsigned)last + 1);
  if (last < 16)
    for (unsigned lun = 0; lun <= last; ++lun)
      discover_lun(s, lun);
}
