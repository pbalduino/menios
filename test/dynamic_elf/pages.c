#ifndef VERSION
#define VERSION 19
#endif
// Whole pages touched by both processes make the resident frame count observable.
__attribute__((aligned(4096))) const unsigned char payload[4096*16] = {[0 ... 65535]=VERSION};
int private_value;
