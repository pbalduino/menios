#include "../../app/mouse/events.h"
#include <assert.h>
#include <string.h>

int main(void) {
  mouse_history_t h = {0};
  mouse_state_t d = {.info = {.id = 7, .transport = MENIOS_POINTER_USB, .max_x = 1000, .max_y = 1000}};
  menios_pointer_event_t e = {.flags = 3, .x = 500, .y = 250, .buttons = 8, .horizontal = -2};
  int x = 1, y = 1;
  mouse_sample(&h, &d, &e, &x, &y, 102, 3, 103);
  assert(x == 51 && y == 28 && strstr(h.lines[0], "press button 4"));
  assert(strstr(h.lines[1], "scroll left -2"));
  e.x = 510;
  e.horizontal = 0;
  mouse_sample(&h, &d, &e, &x, &y, 102, 3, 103);
  assert(strstr(h.lines[h.count-1], "drag start button 4 (51,28) -> (52,28)"));
  e.buttons = 0;
  mouse_sample(&h, &d, &e, &x, &y, 102, 3, 103);
  assert(strstr(h.lines[h.count-1], "drag end button 4"));
  // First sample after a stream loss can have a held button without an observed press.
  d = (mouse_state_t){.info = d.info, .baseline = true};
  h = (mouse_history_t){0};
  e.buttons = 1;
  mouse_sample(&h, &d, &e, &x, &y, 102, 3, 103);
  e.buttons = 0;
  mouse_sample(&h, &d, &e, &x, &y, 102, 3, 103);
  assert(h.count == 1 && strstr(h.lines[0], "release left"));
  return 0;
}
