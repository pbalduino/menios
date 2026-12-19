#ifndef MENIOS_KEYTEXT_H
#define MENIOS_KEYTEXT_H
#include <stdbool.h>
#include <stdint.h>
typedef struct {
  bool international, keypad_active;
  unsigned compose;
  uint32_t first, accent, keypad;
} keytext_t;
/* Set-1 scancodes after E0 and release prefixes have been removed.
 * Returns the number of UTF-8 bytes to enqueue (at most eight). */
unsigned keytext_event(keytext_t *state, unsigned code, bool extended, bool down,
                       bool ctrl, bool alt, unsigned char ascii, char out[8]);
#endif
