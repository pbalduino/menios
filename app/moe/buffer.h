#ifndef MENIOS_APP_MOE_BUFFER_H
#define MENIOS_APP_MOE_BUFFER_H
#include <stdbool.h>
#include <stddef.h>
#define MOE_MAX_FILE 65536
#define MOE_MAX_LINE 4096
#define MOE_TAB_WIDTH 4

typedef struct {
  char text[MOE_MAX_FILE + 1];
  char saved[MOE_MAX_FILE + 1];
  char undo[MOE_MAX_FILE + 1];
  size_t length, cursor, saved_length, undo_length, undo_cursor;
  bool undo_valid, exists;
} moe_buffer_t;

enum {
  MOE_LEFT = 256, MOE_RIGHT, MOE_UP, MOE_DOWN, MOE_HOME, MOE_END,
  MOE_PAGE_UP, MOE_PAGE_DOWN, MOE_DELETE, MOE_UNINDENT
};
bool moe_valid(const char* data, size_t length);
bool moe_dirty(const moe_buffer_t* b);
size_t moe_line_start(const moe_buffer_t* b);
size_t moe_line_end(const moe_buffer_t* b);
size_t moe_column(const moe_buffer_t* b);
size_t moe_row(const moe_buffer_t* b);
bool moe_key(moe_buffer_t* b, int key, size_t page);
#endif
