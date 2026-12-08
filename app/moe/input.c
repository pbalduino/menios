#include "input.h"
#include "buffer.h"
int moe_decode(unsigned char byte, unsigned* state) {
  unsigned previous = *state;
  if(byte == 27) { *state = 1; return -1; }
  if(previous == 0) { return byte; }
  if(previous == 1) { *state = byte == '[' || byte == 'O' ? 2 : 0; return -1; }
  if(previous == 2 && byte >= '0' && byte <= '9') { *state = 10 + byte - '0'; return -1; }
  if(byte >= 0x40 && byte <= 0x7e) {
    *state = 0;
    if(previous == 2) {
      switch(byte) {
        case 'A': return MOE_UP;
        case 'B': return MOE_DOWN;
        case 'C': return MOE_RIGHT;
        case 'D': return MOE_LEFT;
        case 'H': return MOE_HOME;
        case 'F': return MOE_END;
        case 'Z': return MOE_UNINDENT;
      }
    }
    if(byte == '~') {
      switch(previous) {
        case 11: case 17: return MOE_HOME;
        case 14: case 18: return MOE_END;
        case 13: return MOE_DELETE;
        case 15: return MOE_PAGE_UP;
        case 16: return MOE_PAGE_DOWN;
      }
    }
  } else { *state = 99; }
  return -1;
}
