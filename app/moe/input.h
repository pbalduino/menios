#ifndef MENIOS_APP_MOE_INPUT_H
#define MENIOS_APP_MOE_INPUT_H
/* Returns -1 until a key is complete; unsupported escape sequences are ignored. */
int moe_decode(unsigned char byte, unsigned* state);
#endif
