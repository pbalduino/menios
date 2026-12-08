#include "buffer.h"
#include <string.h>

bool moe_valid(const char* data, size_t length) {
  if(length > MOE_MAX_FILE) { return false; }
  size_t line = 0;
  for(size_t i = 0; i < length; i++) {
    unsigned char c = data[i];
    if(c == '\n') { line = 0; continue; }
    if(c != '\t' && (c < 32 || c > 126)) { return false; }
    if(++line > MOE_MAX_LINE) { return false; }
  }
  return true;
}

bool moe_dirty(const moe_buffer_t* b) {
  return b->length != b->saved_length || memcmp(b->text, b->saved, b->length) != 0;
}

size_t moe_line_start(const moe_buffer_t* b) {
  size_t p = b->cursor;
  while(p && b->text[p - 1] != '\n') { p--; }
  return p;
}

size_t moe_line_end(const moe_buffer_t* b) {
  size_t p = b->cursor;
  while(p < b->length && b->text[p] != '\n') { p++; }
  return p;
}

size_t moe_column(const moe_buffer_t* b) {
  size_t col = 0;
  for(size_t p = moe_line_start(b); p < b->cursor; p++) {
    col += b->text[p] == '\t' ? MOE_TAB_WIDTH - col % MOE_TAB_WIDTH : 1;
  }
  return col;
}

size_t moe_row(const moe_buffer_t* b) {
  size_t row = 0;
  for(size_t p = 0; p < b->cursor; p++) { row += b->text[p] == '\n'; }
  return row;
}

/* Validate a replacement before recording undo or changing the live buffer. */
static bool replace(moe_buffer_t* b, size_t at, size_t removed, const char* added, size_t count) {
  if(count > MOE_MAX_FILE - (b->length - removed)) { return false; }
  size_t line = 0, total = b->length - removed + count;
  for(size_t i = 0; i < total; i++) {
    char c = i < at ? b->text[i] : (i < at + count ? added[i - at] : b->text[i - count + removed]);
    if(c == '\n') { line = 0; } else if(++line > MOE_MAX_LINE) { return false; }
  }
  if(!removed && !count) { return true; }
  memcpy(b->undo, b->text, b->length);
  b->undo_length = b->length;
  b->undo_cursor = b->cursor;
  b->undo_valid = true;
  memmove(b->text + at + count, b->text + at + removed, b->length - at - removed);
  if(count) { memcpy(b->text + at, added, count); }
  b->length = total;
  b->text[total] = 0;
  b->cursor = at + count;
  return true;
}

static void vertical(moe_buffer_t* b, int direction, size_t count) {
  size_t col = moe_column(b), start = moe_line_start(b);
  while(count--) {
    if(direction < 0) {
      if(!start) { break; }
      start--;
      while(start && b->text[start - 1] != '\n') { start--; }
    } else {
      size_t end = start;
      while(end < b->length && b->text[end] != '\n') { end++; }
      if(end == b->length) { break; }
      start = end + 1;
    }
  }
  size_t visual = 0;
  b->cursor = start;
  while(b->cursor < b->length && b->text[b->cursor] != '\n') {
    size_t next = visual + (b->text[b->cursor] == '\t' ? MOE_TAB_WIDTH - visual % MOE_TAB_WIDTH : 1);
    if(next > col) { break; }
    visual = next;
    b->cursor++;
  }
}

bool moe_key(moe_buffer_t* b, int key, size_t page) {
  size_t start = moe_line_start(b), end = moe_line_end(b);
  switch(key) {
    case MOE_LEFT: if(b->cursor) { b->cursor--; } return true;
    case MOE_RIGHT: if(b->cursor < b->length) { b->cursor++; } return true;
    case MOE_UP: vertical(b, -1, 1); return true;
    case MOE_DOWN: vertical(b, 1, 1); return true;
    case MOE_PAGE_UP: vertical(b, -1, page); return true;
    case MOE_PAGE_DOWN: vertical(b, 1, page); return true;
    case 1: case MOE_HOME: b->cursor = start; return true;
    case 5: case MOE_END: b->cursor = end; return true;
    case 26:
      if(b->undo_valid) {
        memcpy(b->text, b->undo, b->undo_length);
        b->length = b->undo_length;
        b->text[b->length] = 0;
        b->cursor = b->undo_cursor;
        b->undo_valid = false;
      }
      return true;
    case 4:
      if(end < b->length) { end++; }
      else if(start) { start--; }
      return replace(b, start, end - start, NULL, 0);
    case 8: case 127:
      return !b->cursor || replace(b, b->cursor - 1, 1, NULL, 0);
    case MOE_DELETE:
      return b->cursor == b->length || replace(b, b->cursor, 1, NULL, 0);
    case '\t': {
      size_t cursor = b->cursor;
      if(!replace(b, start, 0, "    ", MOE_TAB_WIDTH)) { return false; }
      b->cursor = cursor + MOE_TAB_WIDTH;
      return true;
    }
    case MOE_UNINDENT: {
      size_t removed = 0, cursor = b->cursor;
      if(start < end && b->text[start] == '\t') { removed = 1; }
      else {
        while(removed < MOE_TAB_WIDTH && start + removed < end && b->text[start + removed] == ' ') { removed++; }
      }
      if(!replace(b, start, removed, NULL, 0)) { return false; }
      b->cursor = cursor >= start + removed ? cursor - removed : start;
      return true;
    }
    case '\r': key = '\n'; break;
    default: break;
  }
  if(key == '\n' || (key >= 32 && key <= 126)) {
    char c = (char)key;
    return replace(b, b->cursor, 0, &c, 1);
  }
  return true;
}
