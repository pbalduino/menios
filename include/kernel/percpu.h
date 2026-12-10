#ifndef MENIOS_KERNEL_PERCPU_H
#define MENIOS_KERNEL_PERCPU_H

#include <stddef.h>
#include <stdbool.h>

// Allocations capture the boot topology. The owner synchronizes remote access
// and waits for every CPU user before releasing the allocation.
struct percpu;
struct percpu* percpu_alloc(size_t size, size_t alignment);
void percpu_free(struct percpu* area);
void* percpu_at(struct percpu* area, size_t cpu);
size_t smp_current_index(void);
bool percpu_initialize_static(void);
void* percpu_static_at(const void* symbol, size_t index);
#define DEFINE_PERCPU(type, name) type name __attribute__((section("menios_percpu")))
#define per_cpu(name, index) (*(__typeof__(name)*)percpu_static_at(&(name), (index)))
#define this_cpu(name) per_cpu(name, smp_current_index())
#define per_cpu_ptr(area, type, index) ((type*)percpu_at((area), (index)))
#define this_cpu_ptr(area, type) per_cpu_ptr((area), type, smp_current_index())

#endif
