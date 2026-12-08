#ifndef MENIOS_APP_MOE_STORAGE_H
#define MENIOS_APP_MOE_STORAGE_H
#include "buffer.h"
#define MOE_PATH_MAX 256
int moe_load(moe_buffer_t* b, const char* path);
/* On replacement failure the original is recoverable at backup, if nonempty. */
int moe_save(moe_buffer_t* b, const char* path, char backup[MOE_PATH_MAX]);
#endif
