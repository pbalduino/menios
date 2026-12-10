#include <kernel/arch/x86_64/apic.h>
#include <kernel/heap.h>
#include <kernel/percpu.h>
#include <kernel/smp.h>

struct percpu {
  size_t count;
  size_t stride;
  uintptr_t base;
};

size_t smp_current_index(void) {
  struct smp_cpu* cpu = smp_find_cpu(apic_current_processor_id());
  return cpu ? (size_t)(cpu - smp_cpu_at(0)) : SIZE_MAX;
}

struct percpu* percpu_alloc(size_t size, size_t alignment) {
  if(!size || !alignment || (alignment & (alignment - 1))) { return NULL; }
  if(alignment < 64) { alignment = 64; }
  size_t mask = alignment - 1;
  if(size > SIZE_MAX - mask) { return NULL; }
  size_t stride = (size + mask) & ~mask;
  size_t count = smp_cpu_count();
  size_t overhead = sizeof(struct percpu) + mask;
  if(count > (SIZE_MAX - overhead) / stride) { return NULL; }
  struct percpu* area = kcalloc(1, overhead + count * stride);
  if(area) {
    area->count = count;
    area->stride = stride;
    area->base = ((uintptr_t)(area + 1) + mask) & ~mask;
  }
  return area;
}

void* percpu_at(struct percpu* area, size_t index) {
  if(!area || index >= area->count) { return NULL; }
  return (void*)(area->base + index * area->stride);
}

void percpu_free(struct percpu* area) {
  kfree(area);
}
