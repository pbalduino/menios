#ifndef MENIOS_KERNEL_OBJECT_CACHE_H
#define MENIOS_KERNEL_OBJECT_CACHE_H

#include <types.h>

struct slab_page;
typedef struct {
  size_t object_size, stride, alignment;
  size_t pages, live, slots, peak_live;
  uint64_t failures, invalid_frees;
  struct slab_page* available;
  struct slab_page* spare;
} object_cache_t;

/* Caller owns a zero-initialized descriptor and synchronizes its lifetime.
 * An object may be returned from a different CPU. Payload is uninitialized.
 * Destroy returns false if objects are still live. */
bool object_cache_init(object_cache_t* cache, size_t bytes, size_t alignment);
void* object_cache_alloc(object_cache_t* cache);
bool object_cache_free(object_cache_t* cache, void* ptr);
void object_cache_drain(object_cache_t* cache);
bool object_cache_destroy(object_cache_t* cache);

#endif
