#include <kernel/percpu.h>
#include <kernel/smp.h>
#include <stdint.h>
#include <stdlib.h>
#include <assert.h>

static struct smp_cpu cpus[3];
void* kcalloc(size_t count, size_t size) { return calloc(count, size); }
void kfree(void* ptr) { free(ptr); }
size_t smp_cpu_count(void) { return 3; }
struct smp_cpu* smp_cpu_at(size_t index) { return &cpus[index]; }
struct smp_cpu* smp_find_cpu(uint32_t id) { return id == 12 ? &cpus[2] : NULL; }
uint32_t apic_current_processor_id(void) { return 12; }

int main(void) {
  struct percpu* area = percpu_alloc(17, 128);
  assert(area && !percpu_at(area, 3));
  for(size_t i = 0; i < 3; ++i) {
    char* slot = percpu_at(area, i);
    assert(((uintptr_t)slot % 128) == 0 && !slot[0]);
    slot[0] = (char)(i + 1);
  }
  assert(*this_cpu_ptr(area, char) == 3);
  assert(*per_cpu_ptr(area, char, 0) == 1);
  assert(!percpu_alloc(0, 1) && !percpu_alloc(1, 3) && !percpu_alloc(SIZE_MAX, 64));
  percpu_free(area);
  return 0;
}
