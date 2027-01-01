#include "report.h"
#include <string.h>

typedef struct {
  uint32_t page, width, count;
  uint8_t id;
  bool negative;
  int32_t minimum, maximum;
} globals_t;
typedef struct {
  uint32_t usages[32], first, last;
  unsigned count;
  bool range;
} locals_t;

static hid_id_t* report_id(hid_layout_t* l, uint8_t id, bool create) {
  for (unsigned i = 0; i < l->ids; ++i)
    if (l->reports[i].id == id)
      return &l->reports[i];
  if (!create || l->ids == 8)
    return NULL;
  hid_id_t* r = &l->reports[l->ids++];
  r->id = id;
  return r;
}
static uint32_t usage_at(const locals_t* local, unsigned n) {
  if (local->range)
    return n <= local->last - local->first ? local->first + n : local->last;
  return local->count ? local->usages[n < local->count ? n : local->count - 1] : 0;
}
static bool fields(hid_layout_t* l, const globals_t* g, const locals_t* u, unsigned flags,
                   bool output) {
  hid_id_t* r = report_id(l, g->id, true);
  if (!r || !g->width || g->width > 32 || g->count > 1024 || (u->range && u->last < u->first))
    return false;
  uint16_t* bits = output ? &r->output_bits : &r->input_bits;
  unsigned start = *bits, end = start + g->width * g->count;
  if (end > 8192)
    return false;
  *bits = end;
  if (flags & 1)
    return true; /* constant/padding */
  bool array = !(flags & 2);
  for (unsigned i = 0; i < g->count; ++i) {
    uint32_t full = usage_at(u, i);
    unsigned page = full >> 16, usage = full & 65535;
    bool keyboard = page == 7 && !output;
    bool axis = page == 1 && (usage == 0x30 || usage == 0x31 || usage == 0x38);
    bool pan = page == 12 && usage == 0x238;
    bool pointer = !output && !array && (page == 9 || (axis || (pan && (flags & 4))));
    bool led = output && !array && page == 8 && usage >= 1 && usage <= 3;
    if (!keyboard && !pointer && !led)
      continue;
    if (l->count == sizeof(l->fields) / sizeof(l->fields[0]))
      return false;
    l->fields[l->count++] = (hid_field_t){.bit = start + i * g->width,
                                          .page = page,
                                          .usage = usage,
                                          .count = array ? g->count : 1,
                                          .width = g->width,
                                          .id = g->id,
                                          .array = array,
                                          .negative = g->negative,
                                          .relative = (flags & 4) != 0,
                                          .output = output};
    if (pointer && axis && !(flags & 4)) {
      if (usage == 0x30) { l->min_x = g->minimum; l->max_x = g->maximum; }
      if (usage == 0x31) { l->min_y = g->minimum; l->max_y = g->maximum; }
    }
    l->keyboard |= keyboard;
    l->pointer |= pointer;
    if (array)
      break;
  }
  return true;
}
/* Track feature offsets independently of the input and LED reports. */
static void feature_fields(hid_layout_t* l, const globals_t* g, const locals_t* u, unsigned flags) {
  /* Unrelated vendor features may be wider or use other IDs than the input
   * reports. An unsupported feature must not disable pointer input. */
  unsigned i = 0;
  while (i < l->feature_count && l->features[i].id != g->id) ++i;
  if (i == l->feature_count) {
    if (i == sizeof(l->features) / sizeof(l->features[0])) return;
    ++l->feature_count;
    l->features[i].id = g->id;
  }
  hid_feature_t* r = &l->features[i];
  if (r->oversized || (uint64_t)g->width * g->count > 8192u - r->bits) {
    r->oversized = true;
    r->has_multiplier = false;
    return;
  }
  unsigned start = r->bits;
  r->bits += g->width * g->count;
  if ((flags & 7) != 2 || !g->width || g->width > 32 || g->minimum < 0 || g->maximum <= g->minimum ||
      (g->width < 32 && (uint32_t)g->maximum >= (1u << g->width)))
    return;
  for (unsigned i = 0; i < g->count; ++i) {
    if (usage_at(u, i) != 0x10048 || l->multiplier_count == 8) continue;
    unsigned m = l->multiplier_count++;
    l->multipliers[m].bit = start + i * g->width;
    l->multipliers[m].width = g->width;
    l->multipliers[m].id = g->id;
    l->multipliers[m].maximum = g->maximum;
    r->has_multiplier = true;
  }
}

bool hid_max_resolution(const hid_layout_t* l, const hid_feature_t* r, uint8_t* p, size_t n) {
  if (!r->has_multiplier || n != (size_t)((r->bits + 7) / 8) + l->numbered)
    return false;
  if (l->numbered && *p++ != r->id) return false;
  for (unsigned i = 0; i < l->multiplier_count; ++i) {
    if (l->multipliers[i].id != r->id) continue;
    for (unsigned j = 0; j < l->multipliers[i].width; ++j) {
      unsigned bit = l->multipliers[i].bit + j;
      uint8_t mask = 1u << (bit % 8);
      if (l->multipliers[i].maximum & (1u << j)) p[bit / 8] |= mask;
      else p[bit / 8] &= ~mask;
    }
  }
  return true;
}

bool hid_layout_parse(hid_layout_t* l, const uint8_t* d, size_t len) {
  memset(l, 0, sizeof(*l));
  globals_t g = {0}, stack[4];
  locals_t u = {0};
  unsigned depth = 0;
  for (size_t i = 0; i < len;) {
    uint8_t tag = d[i++];
    if (tag == 0xfe) {
      if (len - i < 2 || d[i] > len - i - 2)
        return false;
      i += d[i] + 2;
      continue;
    }
    unsigned n = tag & 3;
    if (n == 3)
      n = 4;
    if (n > len - i)
      return false;
    uint32_t v = 0;
    for (unsigned j = 0; j < n; ++j)
      v |= (uint32_t)d[i++] << (8 * j);
    uint32_t usage = n == 4 ? v : (g.page << 16) | v;
    int32_t signed_value = v;
    if (n && n < 4 && (v & (1u << (8 * n - 1))))
      signed_value = (int32_t)(v | (~0u << (8 * n)));
    switch (tag & 0xfc) {
    case 0x04:
      g.page = v;
      break;
    case 0x14:
      g.minimum = signed_value;
      g.negative = signed_value < 0;
      break;
    case 0x24:
      g.maximum = g.negative ? signed_value : (int32_t)v;
      break;
    case 0x74:
      g.width = v;
      break;
    case 0x84:
      if (!v || v > 255)
        return false;
      g.id = v;
      l->numbered = true;
      break;
    case 0x94:
      g.count = v;
      break;
    case 0xa4:
      if (depth == 4)
        return false;
      stack[depth++] = g;
      break;
    case 0xb4:
      if (!depth)
        return false;
      g = stack[--depth];
      break;
    case 0x08:
      if (u.count == 32)
        return false;
      u.usages[u.count++] = usage;
      break;
    case 0x18:
      u.first = usage;
      u.range = true;
      break;
    case 0x28:
      u.last = usage;
      break;
    case 0xb0:
      feature_fields(l, &g, &u, v);
      u = (locals_t){0};
      break;
    case 0x80:
    case 0x90:
      if (!fields(l, &g, &u, v, (tag & 0xfc) == 0x90))
        return false;
      /* fall through */
    case 0xa0:
    case 0xc0:
      u = (locals_t){0};
      break;
    }
  }
  return !depth && (l->keyboard || l->pointer) && !(l->numbered && report_id(l, 0, false));
}
static uint32_t unpack(const uint8_t* p, unsigned start, unsigned width) {
  uint32_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value |= (uint32_t)((p[(start + i) / 8] >> ((start + i) % 8)) & 1) << i;
  return value;
}
bool hid_layout_read(hid_layout_t* l, const uint8_t* p, size_t n, hid_sample_t* s) {
  if (!n)
    return false;
  unsigned id = l->numbered ? *p++ : 0;
  if (l->numbered)
    --n;
  hid_id_t* r = report_id(l, id, false);
  if (!r || !r->input_bits || r->input_bits > n * 8)
    return false;
  uint8_t keys[32] = {0};
  uint32_t buttons = 0;
  *s = (hid_sample_t){0};
  for (unsigned i = 0; i < l->count; ++i) {
    hid_field_t* f = &l->fields[i];
    if (f->id != id || f->output)
      continue;
    for (unsigned j = 0; j < f->count; ++j) {
      uint32_t value = unpack(p, f->bit + j * f->width, f->width);
      int32_t delta = value;
      if (f->negative && f->width < 32 && (value & (1u << (f->width - 1))))
        delta = (int32_t)(value | (~0u << f->width));
      if (f->page == 7) {
        unsigned k = f->array ? value : f->usage;
        if (value && k && k < 4)
          return false; /* keyboard rollover */
        if (value && k < 256)
          keys[k / 8] |= 1u << (k % 8);
      } else {
        s->pointer = true;
        if (f->page == 9 && value && f->usage && f->usage <= 32)
          buttons |= 1u << (f->usage - 1);
        if (f->page == 1 && f->usage == 0x30) {
          s->x = delta;
          s->absolute_x = !f->relative;
        }
        if (f->page == 1 && f->usage == 0x31) {
          s->y = delta;
          s->absolute_y = !f->relative;
        }
        if (f->page == 1 && f->usage == 0x38)
          s->wheel = delta;
        if (f->page == 12 && f->usage == 0x238)
          s->pan = delta;
      }
    }
  }
  memcpy(r->keys, keys, sizeof(keys));
  r->buttons = buttons;
  for (unsigned i = 0; i < l->ids; ++i) {
    for (unsigned j = 0; j < sizeof(keys); ++j)
      s->keys[j] |= l->reports[i].keys[j];
    s->buttons |= l->reports[i].buttons;
  }
  return true;
}
