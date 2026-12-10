#include <kernel/arch/x86_64/gdt.h>
#include <string.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/heap.h>
#include <kernel/percpu.h>
#include <kernel/smp.h>

#ifdef MENIOS_KERNEL
static bool percpu_indices_ready;
#endif

struct percpu {
  size_t count;
  size_t stride;
  uintptr_t base;
};

size_t smp_current_index(void) {
#ifdef MENIOS_KERNEL
  // LSL reads a CPU-local GDT descriptor without accessing MMIO or changing
  // the user FS/GS bases. Use the BSP during early boot before AP startup.
  if(!percpu_indices_ready) { return 0; }
  uint32_t index;
  uint16_t selector = GDT_SELECTOR(GDT_ENTRY_CPU_INDEX, 0);
  asm volatile("lsl %1, %0" : "=r"(index) : "rm"(selector) : "cc");
  return index;
#else
  struct smp_cpu* cpu = smp_find_cpu(apic_current_processor_id());
  return cpu ? (size_t)(cpu - smp_cpu_at(0)) : SIZE_MAX;
#endif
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

#ifdef MENIOS_KERNEL
extern unsigned char __percpu_start[], __percpu_end[];
static struct percpu* static_area;

bool percpu_initialize_static(void) {
  size_t count = smp_cpu_count();
  size_t size = __percpu_end - __percpu_start;
  if(count > 0x100000) { return false; } // byte-granularity segment limit
  if(count > 1 && size) {
    static_area = percpu_alloc(size, 4096);
    if(!static_area) { return false; }
    for(size_t i = 1; i < count; ++i) {
      memcpy(percpu_at(static_area, i), __percpu_start, size);
    }
  }
  percpu_indices_ready = count > 1;
  return true;
}

void* percpu_static_at(const void* symbol, size_t index) {
  if(!index) { return (void*)symbol; } // The linked template is the live BSP copy.
  unsigned char* slot = percpu_at(static_area, index);
  return slot ? slot + ((uintptr_t)symbol - (uintptr_t)__percpu_start) : NULL;
}
#endif
