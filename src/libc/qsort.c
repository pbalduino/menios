#include <stdlib.h>

static void swap_elements(unsigned char* a, unsigned char* b, size_t size) {
  for(size_t i = 0; i < size; ++i) {
    unsigned char tmp = a[i];
    a[i] = b[i];
    b[i] = tmp;
  }
}

void qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) {
  if(base == NULL || compar == NULL || size == 0) {
    return;
  }

  unsigned char* data = (unsigned char*)base;
  for(size_t i = 0; i < nmemb; ++i) {
    size_t min_index = i;
    for(size_t j = i + 1; j < nmemb; ++j) {
      unsigned char* elem = data + j * size;
      unsigned char* min_elem = data + min_index * size;
      if(compar(elem, min_elem) < 0) {
        min_index = j;
      }
    }
    if(min_index != i) {
      swap_elements(data + i * size, data + min_index * size, size);
    }
  }
}
