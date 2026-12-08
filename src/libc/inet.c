#include <arpa/inet.h>
#include <errno.h>
#include <string.h>

uint16_t htons(uint16_t value) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  return __builtin_bswap16(value);
#else
  return value;
#endif
}
uint16_t ntohs(uint16_t value) { return htons(value); }
uint32_t htonl(uint32_t value) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  return __builtin_bswap32(value);
#else
  return value;
#endif
}
uint32_t ntohl(uint32_t value) { return htonl(value); }

int inet_pton(int family, const char* source, void* destination) {
  if(family != AF_INET) { errno = EAFNOSUPPORT; return -1; }
  unsigned char bytes[4];
  for(unsigned i = 0; i < 4; i++) {
    const char* start = source;
    unsigned value = 0, digits = 0;
    while(*source >= '0' && *source <= '9') {
      value = value * 10 + (*source++ - '0');
      if(++digits > 3 || value > 255) { return 0; }
    }
    if(!digits || (digits > 1 && *start == '0')) { return 0; }
    bytes[i] = value;
    if(i < 3) { if(*source++ != '.') { return 0; } }
    else if(*source) { return 0; }
  }
  memcpy(destination, bytes, 4);
  return 1;
}

const char* inet_ntop(int family, const void* source, char* destination, socklen_t size) {
  if(family != AF_INET) { errno = EAFNOSUPPORT; return NULL; }
  const unsigned char* bytes = source;
  char text[INET_ADDRSTRLEN];
  unsigned n = 0;
  for(unsigned i = 0; i < 4; i++) {
    unsigned value = bytes[i];
    if(value >= 100) { text[n++] = '0' + value / 100; }
    if(value >= 10) { text[n++] = '0' + value / 10 % 10; }
    text[n++] = '0' + value % 10;
    if(i < 3) { text[n++] = '.'; }
  }
  text[n++] = 0;
  if(size < n) { errno = ENOSPC; return NULL; }
  memcpy(destination, text, n);
  return destination;
}
