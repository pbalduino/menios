#include <kernel/fonts.h>
#include <stddef.h>
#include "terminus.inc"

const uint8_t *font_glyph(uint32_t code, font_face_t face) {
  size_t index = fallback;
  if (code >= 32 && code <= 126) {
    index = ascii_start + code - 32;
  } else {
    size_t lo = 0, hi = sizeof(glyphs) / sizeof(glyphs[0]);
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      if (glyphs[mid].code == code) { index = mid; break; }
      if (glyphs[mid].code < code) lo = mid + 1;
      else hi = mid;
    }
  }
  return bitmaps[glyphs[index].face[face]];
}
