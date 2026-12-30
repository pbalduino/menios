#include "utils.h"
#include <stdio.h>

#if !FENCE_MALLOC_ACTIVE
#error The upstream fence allocator must be active
#endif

int main(void) {
  enum { rows = 4, width = 33, padded = width + 2 };
  const uint32_t source = 0x80402010, destination = 0xff204060, expected = 0xff504040;
  pixman_image_t* src = fence_image_create_bits(PIXMAN_a8r8g8b8, width, rows, TRUE);
  pixman_image_t* dst = fence_image_create_bits(PIXMAN_a8r8g8b8, width, rows, TRUE);
  uint32_t pixels[rows][padded];
  pixman_image_t* canary = pixman_image_create_bits(PIXMAN_a8r8g8b8, width, rows, &pixels[0][1], padded*4);
  if(!src || !dst || !canary) { return 1; }
  int x = pixman_image_get_width(src) - width;
  int stride = pixman_image_get_stride(src)/4;
  uint32_t* s = pixman_image_get_data(src) + x;
  uint32_t* d = pixman_image_get_data(dst) + x;
  for(int y=0; y<rows; ++y) {
    pixels[y][0] = pixels[y][padded-1] = 0x12345678;
    for(int i=0; i<width; ++i) {
      s[y*stride+i] = source;
      pixels[y][1+i] = d[y*stride+i] = destination;
    }
  }
  pixman_image_composite32(PIXMAN_OP_OVER, src, NULL, dst, x,0,0,0,x,0,width,rows);
  pixman_image_composite32(PIXMAN_OP_OVER, src, NULL, canary, x,0,0,0,0,0,width,rows);
  for(int y=0; y<rows; ++y) {
    if(pixels[y][0]!=0x12345678 || pixels[y][padded-1]!=0x12345678) { return 2; }
    for(int i=0; i<width; ++i) {
      if(pixels[y][1+i] != expected || d[y*stride+i] != expected) { return 3; }
    }
  }
  pixman_image_unref(canary); pixman_image_unref(dst); pixman_image_unref(src);
  return 0;
}
