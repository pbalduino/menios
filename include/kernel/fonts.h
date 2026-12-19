#ifndef MENIOS_KERNEL_FONTS_H
#define MENIOS_KERNEL_FONTS_H
#include <stdint.h>
typedef enum { FONT_NORMAL, FONT_BOLD, FONT_ALTERNATE_BOLD } font_face_t;
/* Sixteen bitmap rows, most significant bit at the left edge. */
const uint8_t *font_glyph(uint32_t code, font_face_t face);
#endif
