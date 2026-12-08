#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../app/moe/buffer.h"
#include "../app/moe/input.h"
static moe_buffer_t b;
static void load(const char* text, size_t cursor) {
  memset(&b, 0, sizeof(b));
  b.length = b.saved_length = strlen(text); b.cursor = cursor;
  strcpy(b.text, text); strcpy(b.saved, text);
}
static void key(int value) { assert(moe_key(&b, value, 3)); }
static void content(const char* expected) { assert(b.length == strlen(expected)); assert(!strcmp(b.text, expected)); }
int main(void) {
  load("", 0); key(4); content(""); key('x'); key('\r'); key('y'); content("x\ny");
  key(MOE_HOME); key(MOE_DELETE); content("x\n"); key(8); content("x"); key(26); content("x\n");
  load("first\nsecond\nlast", 8); key(4); content("first\nlast"); key(26); content("first\nsecond\nlast");
  assert(b.cursor == 8); assert(!moe_dirty(&b));
  key(MOE_END); key(MOE_DOWN); key(4); content("first\nsecond"); key(26); content("first\nsecond\nlast");
  load("one", 1); key(4); content(""); key(26); content("one");
  load("a\n", 2); key(4); content("a"); key(26); content("a\n");
  load("word", 2); key('\t'); content("    word"); assert(b.cursor == 6);
  key(26); content("word"); assert(b.cursor == 2); key('\t'); key(MOE_UNINDENT); content("word");
  key(26); content("    word");
  load("\tword", 1); key(MOE_UNINDENT); content("word"); assert(b.cursor == 0); key(26); content("\tword");
  load("a\nbc\ndef\nghij\n", 0); key(MOE_PAGE_DOWN); assert(moe_row(&b) == 3);
  key(5); assert(moe_column(&b) == 4); key(MOE_UP); assert(moe_column(&b) == 3);
  key(MOE_PAGE_UP); assert(moe_row(&b) == 0); key(1); assert(b.cursor == 0);
  key(MOE_LEFT); assert(b.cursor == 0); key(MOE_UP); assert(b.cursor == 0);
  key(MOE_RIGHT); assert(b.cursor == 1); key(MOE_RIGHT); assert(b.cursor == 2);
  assert(!moe_dirty(&b));
  load("\tAB", 1); assert(moe_column(&b) == 4); key(MOE_END); assert(moe_column(&b) == 6);
  memset(b.text, 'a', MOE_MAX_LINE); b.length = b.cursor = MOE_MAX_LINE; b.text[b.length] = 0;
  assert(!moe_key(&b, 'b', 3)); assert(b.length == MOE_MAX_LINE);
  key('\n'); key('b'); key(MOE_HOME); assert(!moe_key(&b, 8, 3)); assert(b.length == MOE_MAX_LINE + 2);
  memset(&b, 0, sizeof(b));
  for(size_t i = 0; i < MOE_MAX_FILE; i++) { b.text[i] = i % 80 == 79 ? '\n' : 'x'; }
  b.length = b.cursor = MOE_MAX_FILE;
  assert(moe_valid(b.text, b.length)); assert(!moe_key(&b, '\n', 3)); assert(b.length == MOE_MAX_FILE);
  assert(!moe_valid("abc\r\n", 5)); assert(!moe_valid("a\0b", 3)); assert(!moe_valid("\033", 1));
  assert(!moe_valid("\xc3\xa9", 2)); assert(moe_valid("\t\n", 2)); assert(moe_valid("", 0));
  const char* sequences[] = {"\033[A", "\033[B", "\033[C", "\033[D", "\033[H", "\033[F",
                             "\033[3~", "\033[5~", "\033[6~", "\033[Z"};
  int expected[] = {MOE_UP, MOE_DOWN, MOE_RIGHT, MOE_LEFT, MOE_HOME, MOE_END,
                    MOE_DELETE, MOE_PAGE_UP, MOE_PAGE_DOWN, MOE_UNINDENT};
  for(size_t i = 0; i < sizeof(expected)/sizeof(expected[0]); i++) {
    unsigned state = 0; int decoded = -1;
    for(const char* p = sequences[i]; *p; p++) { decoded = moe_decode(*p, &state); }
    assert(decoded == expected[i]); assert(state == 0);
  }
  puts("moe: editing, undo, navigation, input and bounds passed");
}
