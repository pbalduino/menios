#pragma once
#include <menios/pointer.h>

typedef struct pointer_source pointer_source_t;
void pointer_initialize(void);
pointer_source_t* pointer_attach(const menios_pointer_device_t* info);
void pointer_detach(pointer_source_t* source);
void pointer_motion(pointer_source_t* source, int x, int y, int wheel, int pan,
                    unsigned buttons, unsigned flags);
