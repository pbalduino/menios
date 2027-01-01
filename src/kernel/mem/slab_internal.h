#ifndef MENIOS_KERNEL_SLAB_INTERNAL_H
#define MENIOS_KERNEL_SLAB_INTERNAL_H

#include <kernel/object_cache.h>

/* Private to kmalloc.c. All links, bitmaps and page ownership change under
 * heap_lock. Index membership is checked before dereferencing a page. */
typedef struct slab_page {
  struct slab_page *next, *prev, *hash_next;
  object_cache_t* cache;
  uint16_t start, count, used;
  uint64_t allocated[4];
#ifdef MENIOS_ALLOC_PROFILE
  uint16_t requested[256];
#endif
} slab_page_t;

#define SLAB_HASH_BUCKETS 256
static slab_page_t* slab_index[SLAB_HASH_BUCKETS];
static size_t slab_page_count, slab_live_count, slab_slot_bytes, slab_capacity_bytes;

static size_t slab_hash(const void* ptr) {
  return ((uintptr_t)ptr / PAGE_SIZE) % SLAB_HASH_BUCKETS;
}

static slab_page_t* slab_lookup(const void* ptr) {
  uintptr_t base = (uintptr_t)ptr & ~(uintptr_t)(PAGE_SIZE - 1);
  for(slab_page_t* p = slab_index[slab_hash(ptr)]; p; p = p->hash_next) {
    if((uintptr_t)p == base) return p;
  }
  return NULL;
}

static void slab_link(slab_page_t* page) {
  object_cache_t* cache = page->cache;
  page->prev = NULL;
  page->next = cache->available;
  if(page->next) page->next->prev = page;
  cache->available = page;
}

static void slab_unlink(slab_page_t* page) {
  if(page->prev) page->prev->next = page->next;
  else page->cache->available = page->next;
  if(page->next) page->next->prev = page->prev;
  page->prev = page->next = NULL;
}

static slab_page_t* slab_refill(object_cache_t* cache) {
  slab_page_t* page = heap_acquire_pages(1);
  if(!page) {
    ++cache->failures;
    return NULL;
  }
  memset(page, 0, sizeof(*page));
  page->cache = cache;
  page->start = align_up(sizeof(*page), cache->alignment);
  page->count = (PAGE_SIZE - page->start) / cache->stride;
  size_t hash = slab_hash(page);
  page->hash_next = slab_index[hash];
  slab_index[hash] = page;
  slab_link(page);
  ++cache->pages;
  ++slab_page_count;
  cache->slots += page->count;
  slab_capacity_bytes += page->count * cache->stride;
  return page;
}

static void slab_retire(slab_page_t* page) {
  object_cache_t* cache = page->cache;
  slab_page_t** link = &slab_index[slab_hash(page)];
  while(*link != page) link = &(*link)->hash_next;
  *link = page->hash_next;
  slab_unlink(page);
  if(cache->spare == page) cache->spare = NULL;
  --cache->pages;
  --slab_page_count;
  cache->slots -= page->count;
  slab_capacity_bytes -= page->count * cache->stride;
  heap_release_pages((virt_addr_t)page, 1);
}

static void* slab_alloc_locked(object_cache_t* cache, size_t requested) {
  slab_page_t* page = cache->available;
  if(!page && !(page = slab_refill(cache))) return NULL;
  unsigned word = 0;
  while(page->allocated[word] == UINT64_MAX) ++word;
  unsigned bit = __builtin_ctzll(~page->allocated[word]);
  unsigned slot = 64 * word + bit;
  page->allocated[word] |= 1ull << bit;
  HEAP_MEASURE(page->requested[slot] = requested);
  (void)requested;
  if(cache->spare == page) cache->spare = NULL;
  if(++page->used == page->count) slab_unlink(page);
  ++cache->live;
  if(cache->live > cache->peak_live) cache->peak_live = cache->live;
  ++slab_live_count;
  slab_slot_bytes += cache->stride;
  return (uint8_t*)page + page->start + slot * cache->stride;
}

static int slab_slot(slab_page_t* page, const void* ptr) {
  uintptr_t offset = (uintptr_t)ptr - (uintptr_t)page;
  if(offset < page->start) return -1;
  offset -= page->start;
  size_t stride = page->cache->stride;
  if(offset % stride) return -1;
  size_t slot = offset / stride;
  if(slot >= page->count) return -1;
  return (int)slot;
}

static bool slab_allocated(slab_page_t* page, int slot) {
  return slot >= 0 && (page->allocated[slot / 64] & (1ull << (slot % 64)));
}

static void slab_free_locked(slab_page_t* page, unsigned slot) {
  object_cache_t* cache = page->cache;
  page->allocated[slot / 64] &= ~(1ull << (slot % 64));
  if(page->used-- == page->count) slab_link(page);
  --cache->live;
  --slab_live_count;
  slab_slot_bytes -= cache->stride;
  if(!page->used) {
    if(cache->spare) slab_retire(page);
    else cache->spare = page;
  }
}

bool object_cache_init(object_cache_t* cache, size_t bytes, size_t alignment) {
  if(!cache || cache->stride || !bytes || bytes > PAGE_SIZE / 2 ||
     !alignment || alignment > PAGE_SIZE / 2 || (alignment & (alignment - 1))) return false;
  if(alignment < HEAP_ALIGNMENT) alignment = HEAP_ALIGNMENT;
  *cache = (object_cache_t){.object_size = bytes, .stride = align_up(bytes, alignment), .alignment = alignment};
  return true;
}

void* object_cache_alloc(object_cache_t* cache) {
  if(!cache || !cache->stride) return NULL;
  uint64_t flags = heap_lock_acquire();
  HEAP_MEASURE(metrics.scan_steps = 0);
  void* result = slab_alloc_locked(cache, cache->object_size);
  if(result) heap_record_allocation(result, cache->object_size, cache->stride,
                                    (uintptr_t)__builtin_return_address(0));
  heap_lock_release(flags);
  return result;
}

bool object_cache_free(object_cache_t* cache, void* ptr) {
  if(!cache || !cache->stride) return false;
  uint64_t flags = heap_lock_acquire();
  slab_page_t* page = slab_lookup(ptr);
  int slot = page && page->cache == cache ? slab_slot(page, ptr) : -1;
  if(!slab_allocated(page, slot)) slot = -1;
  if(slot < 0) ++cache->invalid_frees;
  else {
    HEAP_MEASURE(alloc_count(&metrics.counts.frees); metrics.counts.live_requested -= page->requested[slot];
                 metrics.block_bytes -= cache->stride);
    menios_profile_remove(&heap_profiler, ptr);
    slab_free_locked(page, (unsigned)slot);
    HEAP_MEASURE(alloc_observe(&metrics.free_ticks, alloc_ticks() - metrics.lock_start));
  }
  heap_lock_release(flags);
  return slot >= 0;
}

void object_cache_snapshot(const object_cache_t* cache, object_cache_stats_t* out) {
  uint64_t flags = heap_lock_acquire();
  *out = (object_cache_stats_t){cache->object_size, cache->pages, cache->live, cache->peak_live,
                               cache->slots, cache->failures, cache->invalid_frees};
  heap_lock_release(flags);
}

void object_cache_drain(object_cache_t* cache) {
  if(!cache) return;
  uint64_t flags = heap_lock_acquire();
  if(cache->spare) slab_retire(cache->spare);
  heap_lock_release(flags);
}

bool object_cache_destroy(object_cache_t* cache) {
  if(!cache || !cache->stride) return false;
  uint64_t flags = heap_lock_acquire();
  bool idle = !cache->live;
  if(idle) {
    if(cache->spare) slab_retire(cache->spare);
    *cache = (object_cache_t){0};
  }
  heap_lock_release(flags);
  return idle;
}

#endif
