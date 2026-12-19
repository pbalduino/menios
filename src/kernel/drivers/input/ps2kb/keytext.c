#include <kernel/drivers/input/keytext.h>
#include <menios/unicode.h>
#include <string.h>

static uint32_t accent_mark(uint32_t key) {
  switch(key) {
    case '\'': return 0x301;
    case '"': return 0x308;
    case '~': return 0x303;
    case '^': return 0x302;
    case '`': return 0x300;
    default: return 0;
  }
}

static uint32_t compose(uint32_t first, uint32_t second) {
  uint32_t mark = accent_mark(first);
  if(mark) return unicode_compose_pair(second, mark);
  static const struct { unsigned char a, b; uint32_t cp; } pairs[] = {
    {'a','e',0xe6}, {'A','E',0xc6}, {'o','e',0x153}, {'O','E',0x152},
    {'s','s',0xdf}, {'o','/',0xf8}, {'<','<',0xab}, {'>','>',0xbb}
  };
  for(size_t i = 0; i < sizeof(pairs)/sizeof(pairs[0]); ++i)
    if(pairs[i].a == first && pairs[i].b == second) return pairs[i].cp;
  return 0;
}

unsigned keytext_event(keytext_t *s, unsigned code, bool extended, bool down,
                       bool ctrl, bool alt, unsigned char ch, char out[8]) {
  if(down && !extended && ctrl && alt && (code == 0x3b || code == 0x3c)) {
    *s = (keytext_t){ .international = code == 0x3c };
    return 0;
  }
  if(!down && !extended && code == 0x38 && s->keypad_active) {
    uint32_t cp = s->keypad;
    s->keypad = 0;
    s->keypad_active = false;
    return cp ? utf8_encode(cp, out) : 0;
  }
  if(!down) return 0;
  if(extended) {
    if(code == 0x5d) { s->compose = 1; s->accent = 0; }
    return 0;
  }
  if(alt && code >= 0x47 && code <= 0x52) {
    static const char digits[] = "789-456+1230";
    char d = digits[code - 0x47];
    if(d >= '0' && d <= '9') {
      s->keypad_active = true;
      if(s->keypad <= 0x10ffff) s->keypad = s->keypad * 10 + (d - '0');
      return 0;
    }
  }
  if(!ch) return 0;
  if(ch < 32 || ctrl) {
    s->compose = s->accent = 0;
    out[0] = ch;
    return 1;
  }
  if(s->compose == 1) { s->first = ch; s->compose = 2; return 0; }
  if(s->compose || s->accent) {
    uint32_t first = s->accent ? s->accent : s->first;
    uint32_t cp = s->accent && (ch == ' ' || ch == first) ? first : compose(first, ch);
    s->compose = s->accent = 0;
    if(cp) return utf8_encode(cp, out);
    out[0] = first;
    out[1] = ch;
    return 2;
  }
  if(s->international && accent_mark(ch)) { s->accent = ch; return 0; }
  out[0] = ch;
  return 1;
}
