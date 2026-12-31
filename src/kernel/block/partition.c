#include <kernel/partition.h>
#include <kernel/console.h>
#include <kernel/heap.h>
#include <string.h>

#define MAX_PARTS 128
struct part { uint64_t first, count; unsigned slot; enum partition_kind kind; uint8_t uuid[16]; };
struct table { struct part parts[MAX_PARTS]; unsigned count; };

static uint32_t le32(const uint8_t* p) { uint32_t x; memcpy(&x,p,sizeof(x)); return x; }
static uint64_t le64(const uint8_t* p) { uint64_t x; memcpy(&x,p,sizeof(x)); return x; }

static uint32_t crc32(const uint8_t* p, size_t size) {
  uint32_t value = ~0u;
  while(size--) {
    value ^= *p++;
    for(unsigned bit = 0; bit < 8; ++bit) { value = (value >> 1) ^ (0xedb88320u & -(value & 1)); }
  }
  return ~value;
}

static bool add(struct table* t, uint64_t first, uint64_t count, unsigned slot, enum partition_kind kind) {
  if(!first || !count || t->count == MAX_PARTS) { return false; }
  for(unsigned i = 0; i < t->count; ++i) {
    struct part* p = &t->parts[i];
    if(first < p->first + p->count && p->first < first + count) { return false; }
  }
  t->parts[t->count++] = (struct part){first,count,slot,kind,{0}};
  return true;
}

static bool gpt(block_device_t* d, uint64_t lba, uint8_t* buf, struct table* t) {
  if(!block_device_read(d,lba,buf,1) || memcmp(buf,"EFI PART",8)) { return false; }
  uint32_t size = le32(buf+12), crc = le32(buf+16), entries = le32(buf+80), stride = le32(buf+84);
  uint64_t low = le64(buf+40), high = le64(buf+48), start = le64(buf+72);
  if(size < 92 || size > d->block_size || le32(buf+8) != 0x10000 || le64(buf+24) != lba ||
     le64(buf+32) != (lba == 1 ? d->block_count-1 : 1) || low < 2 || low > high ||
     high >= d->block_count-1 || !entries || entries > MAX_PARTS || stride < 128 ||
     stride > d->block_size || (stride & (stride-1))) { return false; }
  memset(buf+16,0,4);
  if(crc32(buf,size) != crc) { return false; }
  size_t bytes = (size_t)entries * stride;
  size_t blocks = (bytes + d->block_size-1)/d->block_size;
  if(start < 2 || start >= d->block_count || blocks > d->block_count-start ||
     (lba == 1 ? start+blocks > low : start <= high || start+blocks > lba)) { return false; }
  uint8_t* records = kmalloc(blocks*d->block_size);
  if(!records) { return false; }
  bool ok = block_device_read(d,start,records,blocks) && crc32(records,bytes) == le32(buf+88);
  static const uint8_t empty[16], efi[16] = {0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0,0xa0,0xc9,0x3e,0xc9,0x3b};
  static const uint8_t linux_fs[16] = {0xaf,0x3d,0xc6,0x0f,0x83,0x84,0x72,0x47,0x8e,0x79,0x3d,0x69,0xd8,0x47,0x7d,0xe4};
  t->count = 0;
  for(unsigned i = 0; ok && i < entries; ++i) {
    const uint8_t* p = records + i*stride;
    if(!memcmp(p,empty,16)) { continue; }
    uint64_t first = le64(p+32), last = le64(p+40);
    enum partition_kind kind = !memcmp(p,efi,16) ? PART_EFI : !memcmp(p,linux_fs,16) ? PART_LINUX : PART_OTHER;
    ok = first >= low && first <= last && last <= high && add(t,first,last-first+1,i+1,kind);
    if(ok) { memcpy(t->parts[t->count-1].uuid,p+16,16); }
  }
  kfree(records);
  return ok;
}

static bool parse(block_device_t* d, uint8_t* b, struct table* t) {
  if(!block_device_read(d,0,b,1) || b[510] != 0x55 || b[511] != 0xaa) { return false; }
  d->mbr_signature = le32(b+440);
  for(unsigned i = 0; i < 4; ++i) {
    if(b[446+16*i+4] == 0xee) { return gpt(d,1,b,t) || gpt(d,d->block_count-1,b,t); }
  }
  for(unsigned i = 0; i < 4; ++i) {
    uint8_t* p = b+446+16*i;
    unsigned type = p[4];
    if(!type) { continue; }
    uint64_t first = le32(p+8), count = le32(p+12);
    if((p[0] && p[0] != 0x80) || first >= d->block_count || count > d->block_count-first) { return false; }
    enum partition_kind kind = type == 0x83 ? PART_LINUX : type == 0xef ? PART_EFI :
                               (type == 11 || type == 12) ? PART_FAT : PART_OTHER;
    if(!add(t,first,count,i+1,kind)) { return false; }
  }
  return true;
}

static bool slice_read(block_device_t* s, uint64_t lba, void* buf, size_t count) {
  return lba < s->block_count && count <= s->block_count-lba &&
         block_device_read(s->parent, s->first_sector+lba, buf, count);
}
static bool slice_write(block_device_t* s, uint64_t lba, const void* buf, size_t count) {
  return lba < s->block_count && count <= s->block_count-lba &&
         block_device_write(s->parent, s->first_sector+lba, buf, count);
}
static bool slice_flush(block_device_t* s) { return block_device_flush(s->parent); }
static const block_device_ops_t slice_ops = {slice_read, slice_write, slice_flush};

static void release_slice(block_device_t *s) {
  block_device_put(s->parent);
  kfree(s);
}

bool partition_scan(block_device_t* d) {
  if(!d || d->parent || d->block_count < 3 || d->block_size < 512 || d->block_size > 4096) { return false; }
  struct table* t = kcalloc(1,sizeof(*t));
  uint8_t* buf = kmalloc(d->block_size);
  bool ok = t && buf && parse(d,buf,t);
  block_device_t* slices[MAX_PARTS];
  unsigned made = 0;
  for(unsigned i = 0; ok && i < t->count; ++i) {
    struct part* p = &t->parts[i];
    block_device_t* s = kcalloc(1,sizeof(*s));
    if(!s) { ok = false; break; }
    s->block_size = d->block_size;
    s->block_count = p->count;
    s->parent = d;
    s->first_sector = p->first;
    s->partition_kind = p->kind;
    s->partition_slot = p->slot;
    memcpy(s->partition_uuid,p->uuid,sizeof(p->uuid));
    s->ops = &slice_ops;
    if(strlen(d->name) > sizeof(s->name)-6) { kfree(s); ok = false; break; }
    vprintk(s->name,"%sp%u",d->name,p->slot);
    if(d->release) {
      block_device_get(d);
      s->release = release_slice;
    }
    if(!block_device_register(s)) { block_device_put(d); kfree(s); ok = false; break; }
    slices[made++] = s;
  }
  if(!ok) {
    while(made) { block_device_t* s = slices[--made]; block_device_unregister(s); if(!d->release) kfree(s); }
  }
  kfree(t); kfree(buf);
  return ok;
}
