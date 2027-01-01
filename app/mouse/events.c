#include "events.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void mouse_note(mouse_history_t* h, const menios_pointer_device_t* d,
                uint64_t ns, bool movement, const char* format, ...) {
  if (!(movement && h->last_move && h->last_source == d->id)) {
    if (h->count == MOUSE_HISTORY) {
      memmove(h->lines, h->lines + 1, sizeof(h->lines) - sizeof(h->lines[0]));
      --h->count;
    }
    ++h->count;
  }
  h->last_move = movement;
  h->last_source = d->id;
  char message[100];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);
  snprintf(h->lines[h->count - 1], sizeof(h->lines[0]), "%lums %s #%u  %s",
           (unsigned long)(ns / 1000000), d->transport == MENIOS_POINTER_PS2 ? "PS/2" : "USB",
           d->id, message);
}

static int coordinate(int pos, int32_t value, bool absolute, int32_t lo, int32_t hi,
                      int first, int last) {
  int64_t next = (int64_t)pos + value;
  if (absolute) {
    if (hi <= lo) return pos;
    next = first + ((int64_t)value - lo) * (last - first) / ((int64_t)hi - lo);
  }
  return next < first ? first : next > last ? last : (int)next;
}

void mouse_sample(mouse_history_t* h, mouse_state_t* d, const menios_pointer_event_t* e,
                  int* x, int* y, int columns, int first_row, int rows) {
  bool abs_x = e->flags & MENIOS_POINTER_ABSOLUTE_X;
  bool abs_y = e->flags & MENIOS_POINTER_ABSOLUTE_Y;
  bool moved_x = abs_x ? d->have_sample && e->x != d->sample.x : e->x != 0;
  bool moved_y = abs_y ? d->have_sample && e->y != d->sample.y : e->y != 0;
  bool moved = moved_x || moved_y;
  *x = coordinate(*x, e->x, abs_x, d->info.min_x, d->info.max_x, 1, columns - 1);
  *y = coordinate(*y, e->y, abs_y, d->info.min_y, d->info.max_y, first_row, rows);
  if (moved || !d->have_sample || (e->buttons & ~d->held)) {
    d->last_x = *x;
    d->last_y = *y;
  }
  d->sample = *e;
  d->have_sample = true;
  if (d->baseline) {
    // A held button may predate a lost record. Only a fresh press starts a gesture.
    d->held = e->buttons;
    d->baseline = false;
  }
  if (moved && !(d->pressed & d->held))
    mouse_note(h, &d->info, e->time_ns, true, "move (%d,%d)", *x, *y);
  for (unsigned i = 0; i < 32; ++i) {
    uint32_t bit = 1u << i;
    if (!((d->held | e->buttons) & bit)) continue;
    char extra[16];
    snprintf(extra, sizeof(extra), "button %u", i + 1);
    const char* name = i == 0 ? "left" : i == 1 ? "right" : i == 2 ? "middle" : extra;
    if (!(d->held & bit)) {
      d->origin_x[i] = *x;
      d->origin_y[i] = *y;
      d->pressed |= bit;
      mouse_note(h, &d->info, e->time_ns, false, "press %s (%d,%d)", name, *x, *y);
    } else if (moved && (d->pressed & bit)) {
      bool ongoing = d->dragging & bit;
      mouse_note(h, &d->info, e->time_ns, ongoing, "drag %s %s (%d,%d) -> (%d,%d)",
                 ongoing ? "move" : "start", name, d->origin_x[i], d->origin_y[i], *x, *y);
      d->dragging |= bit;
    }
    if (!(e->buttons & bit)) {
      mouse_note(h, &d->info, e->time_ns, false, "release %s (%d,%d)", name, d->last_x, d->last_y);
      if (d->dragging & bit)
        mouse_note(h, &d->info, e->time_ns, false, "drag end %s (%d,%d) -> (%d,%d)",
                   name, d->origin_x[i], d->origin_y[i], d->last_x, d->last_y);
      else if (d->pressed & bit)
        mouse_note(h, &d->info, e->time_ns, false, "click %s (%d,%d)", name, d->last_x, d->last_y);
      d->pressed &= ~bit;
      d->dragging &= ~bit;
    }
  }
  d->held = e->buttons;
  if (e->wheel)
    mouse_note(h, &d->info, e->time_ns, false, "scroll %s %+d", e->wheel > 0 ? "up" : "down", e->wheel);
  if (e->horizontal)
    mouse_note(h, &d->info, e->time_ns, false, "scroll %s %+d", e->horizontal > 0 ? "right" : "left", e->horizontal);
}
