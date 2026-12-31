#pragma once

#include <stdbool.h>
#include <menios/input.h>

void keyboard_event_push(const menios_key_event_t* event);
bool keyboard_event_try_pop(menios_key_event_t* event);

#include <kernel/drivers/input/keytext.h>
typedef struct {
  bool left_shift, right_shift, left_ctrl, right_ctrl, left_alt, right_alt, caps_lock;
  keytext_t keytext;
} keyboard_state_t;
void keyboard_set1(keyboard_state_t *state, uint8_t code, bool extended, bool pressed);
