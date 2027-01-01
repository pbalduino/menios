#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Input and LED output fields on the Keyboard, Button, Desktop and Consumer pages. */
typedef struct {
  uint16_t bit, usage, page, count;
  uint8_t id, width;
  bool array, relative, negative, output;
} hid_field_t;
typedef struct {
  uint8_t id, keys[32];
  uint16_t input_bits, output_bits;
  uint32_t buttons;
} hid_id_t;
typedef struct {
  uint8_t id;
  uint16_t bits;
  bool has_multiplier, oversized;
} hid_feature_t;
typedef struct {
  hid_field_t fields[160];
  hid_feature_t features[8];
  hid_id_t reports[8];
  struct {
    uint16_t bit;
    uint8_t id, width;
    uint32_t maximum;
  } multipliers[8];
  unsigned feature_count, multiplier_count;
  unsigned count, ids;
  int32_t min_x, max_x, min_y, max_y;
  bool numbered, keyboard, pointer;
} hid_layout_t;
typedef struct {
  uint8_t keys[32];
  uint32_t buttons;
  int32_t x, y, wheel, pan;
  bool pointer, absolute_x, absolute_y;
} hid_sample_t;
bool hid_layout_parse(hid_layout_t* layout, const uint8_t* desc, size_t len);
bool hid_max_resolution(const hid_layout_t* layout, const hid_feature_t* report, uint8_t* packet, size_t len);
bool hid_layout_read(hid_layout_t* layout, const uint8_t* packet, size_t len, hid_sample_t* sample);
