#ifndef MENIOS_KERNEL_PERCPU_H
#define MENIOS_KERNEL_PERCPU_H

#include <stddef.h>

// Allocations capture the boot topology. The owner synchronizes remote access
// and waits for every CPU user before releasing the allocation.
struct percpu;
struct percpu* percpu_alloc(size_t size, size_t alignment);
void percpu_free(struct percpu* area);
void* percpu_at(struct percpu* area, size_t cpu);
size_t smp_current_index(void);
#define per_cpu_ptr(area, type, index) ((type*)percpu_at((area), (index)))
#define this_cpu_ptr(area, type) per_cpu_ptr((area), type, smp_current_index())

#endif
