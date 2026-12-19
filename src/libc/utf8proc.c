/* Upstream v2.11.3, e5e799221b45bbb90f5fdc5c69b6b8dfbf017e78.
 * Use the kernel heap only in the freestanding kernel build. */
#include "../../vendor/utf8proc/utf8proc.h"
#ifdef MENIOS_KERNEL
#include <kernel/heap.h>
#define malloc kmalloc
#define realloc krealloc
#define free kfree
#endif
#include "../../vendor/utf8proc/utf8proc.c"
