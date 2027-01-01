#pragma once
#include <menios/pointer.h>
#include <stdbool.h>

#define MOUSE_HISTORY 8
typedef struct {
  menios_pointer_device_t info;
  uint32_t held, pressed, dragging;
  bool baseline, have_sample;
  int origin_x[32], origin_y[32], last_x, last_y;
  menios_pointer_event_t sample;
} mouse_state_t;

typedef struct {
  char lines[MOUSE_HISTORY][160];
  unsigned count;
  bool last_move;
  uint32_t last_source;
} mouse_history_t;

void mouse_note(mouse_history_t* history, const menios_pointer_device_t* device,
                uint64_t ns, bool movement, const char* format, ...);
void mouse_sample(mouse_history_t* history, mouse_state_t* device,
                  const menios_pointer_event_t* sample, int* x, int* y,
                  int columns, int first_row, int rows);
