#include <stddef.h>
void* memcpy(void* dest, const void* src, size_t length) {
  unsigned char* d = dest;
  const unsigned char* s = src;
  while(length--) { *d++ = *s++; }
  return dest;
}
void* memset(void* dest, int c, size_t length) {
  unsigned char* d = dest;
  while(length--) { *d++ = c; }
  return dest;
}
int memcmp(const void* a, const void* b, size_t length) {
  const unsigned char *x = a, *y = b;
  for(size_t i=0; i<length; ++i) { if(x[i] != y[i]) { return x[i] - y[i]; } }
  return 0;
}
size_t strlen(const char* s) {
  size_t n = 0;
  while(s[n]) { ++n; }
  return n;
}
int strcmp(const char* a, const char* b) {
  while(*a && *a == *b) { ++a; ++b; }
  return (unsigned char)*a - (unsigned char)*b;
}
