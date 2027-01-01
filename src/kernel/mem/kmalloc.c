#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <types.h>

#include <kernel/heap.h>
#include <kernel/allocator_metrics.h>
#include <kernel/kernel.h>
#include <kernel/spinlock.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <menios/alloc_profile_internal.h>

#define HEAP_ALIGNMENT      16UL
#define HEAP_MINIMUM_PAGES   1UL
#define HEAP_REGION_CAP     8192UL

#define KHEAP_BASE  0xffffc00000000000ull
#define KHEAP_SIZE  (256ull * 1024 * 1024ull)
#define KHEAP_LIMIT (KHEAP_BASE + KHEAP_SIZE)

typedef struct heap_region_t heap_region_t;

struct heap_region_t {
  heap_node_p      base;
  size_t           size_bytes;
  size_t           page_count;
  bool             managed;
  heap_region_t*   next;
};

static bool            heap_freed = false;
static heap_node_p     heap;
static heap_node_p     heap_tail;
static spinlock_t      heap_lock;
static heap_diagnostics_t heap_diagnostics;
static uint64_t heap_released_pages;
static menios_profiler_t heap_profiler;
static heap_region_t*  heap_regions_head;
static heap_region_t*  heap_regions_tail;
static heap_region_t   heap_region_entries[HEAP_REGION_CAP];
static bool            heap_region_used[HEAP_REGION_CAP];
static virt_addr_t     heap_next_vaddr = KHEAP_BASE;

#ifdef MENIOS_ALLOC_PROFILE
static struct {
  heap_metrics_t counts;
  uint64_t block_bytes, committed, scan_steps, lock_start;
  alloc_distribution_t scan, alloc_ticks, free_ticks, wait_ticks, irq_ticks;
} metrics;
#define HEAP_MEASURE(code) do { code; } while(0)
static void heap_peak(uint64_t* peak, uint64_t value) {
  if(value > *peak) *peak = value;
}
#else
#define HEAP_MEASURE(code) do {} while(0)
#endif

typedef struct heap_vrange_t {
  virt_addr_t base;
  size_t      size;
  struct heap_vrange_t* next;
} heap_vrange_t;

static heap_vrange_t   heap_vrange_entries[HEAP_REGION_CAP];
static bool            heap_vrange_used[HEAP_REGION_CAP];
static heap_vrange_t*  heap_vrange_head;

static void heap_virtual_reset(void);
static void heap_set_errno(int err);
static heap_vrange_t* heap_vrange_alloc(void);
static void heap_vrange_free(heap_vrange_t* entry);
static bool heap_virtual_acquire(size_t bytes, virt_addr_t* out, bool* used_free);
static void heap_virtual_release(virt_addr_t base, size_t bytes);

static inline void heap_reset_lock(void) {
  spinlock_init(&heap_lock);
  heap_next_vaddr = KHEAP_BASE;
  heap_virtual_reset();
}

// The timer/scheduler also uses the heap. A preempted holder must not leave
// another task or interrupt spinning on a lock it cannot release.
static uint64_t heap_lock_acquire(void) {
  uint64_t flags = interrupts_save_disable();
#ifdef MENIOS_ALLOC_PROFILE
  uint64_t start = alloc_ticks();
#endif
  spinlock_lock(&heap_lock);
  HEAP_MEASURE(metrics.lock_start = start; alloc_observe(&metrics.wait_ticks, alloc_ticks() - start));
  return flags;
}

static void heap_lock_release(uint64_t flags) {
  HEAP_MEASURE(alloc_observe(&metrics.irq_ticks, alloc_ticks() - metrics.lock_start));
  spinlock_unlock(&heap_lock);
  interrupts_restore(flags);
}

/* Called under heap_lock or during single-CPU bootstrap. Page tables record
 * frame ownership. A failed detach keeps the virtual span quarantined. */
static size_t page_ranges;
static bool heap_detach_pages(virt_addr_t base, size_t pages) {
  phys_addr_t root = read_cr3();
  bool clean = true;
  for(size_t i = 0; i < pages; ++i) {
    if(pmm_unmap_page_in_root(root, base + i * PAGE_SIZE)) ++heap_released_pages;
    else clean = false;
  }
  return clean;
}

static void* heap_acquire_pages(size_t pages) {
  if(!pages || pages > KHEAP_SIZE / PAGE_SIZE || page_ranges >= HEAP_REGION_CAP - 1) return NULL;
  size_t bytes = pages * PAGE_SIZE;
  bool from_hole;
  virt_addr_t base;
  if(!heap_virtual_acquire(bytes, &base, &from_hole)) return NULL;
  phys_addr_t root = read_cr3();
  size_t mapped = 0;
  while(mapped < pages) {
    phys_addr_t frame = pmm_alloc_pages(1);
    if(!frame) break;
    if(!pmm_map_new_kernel_page(root, base + mapped * PAGE_SIZE, frame)) {
      pmm_free_pages(frame, 1);
      break;
    }
    ++mapped;
  }
  if(mapped != pages) {
    if(heap_detach_pages(base, mapped)) {
      if(from_hole) heap_virtual_release(base, bytes);
    } else {
      if(!from_hole) heap_next_vaddr += bytes;
      ++page_ranges;
      serial_printf("heap: quarantined incomplete mapping at %lx\n", base);
    }
    return NULL;
  }
  if(!from_hole) heap_next_vaddr += bytes;
  ++page_ranges;
  HEAP_MEASURE(metrics.committed += bytes;
               heap_peak(&metrics.counts.peak_committed, metrics.committed));
  return (void*)base;
}

static void heap_release_pages(virt_addr_t base, size_t pages) {
  if(!heap_detach_pages(base, pages)) {
    serial_printf("heap: quarantined incomplete release at %lx\n", base);
    return;
  }
  --page_ranges;
  HEAP_MEASURE(metrics.committed -= pages * PAGE_SIZE);
  heap_virtual_release(base, pages * PAGE_SIZE);
}

void dump_heap(heap_node_p heap, size_t size) {
  serial_printf("dump_heap: %p\n", heap);
  for(size_t i = 0; i < size; i++) {

    if(i % 16 == 0) {
      if(i != 0) {
        serial_puts("   ");
        for(size_t j = i - 15; j <= i; j++) {
          uint8_t byte = ((uint8_t*)heap)[j];
          if(byte >= 32 && byte <= 126) {
            serial_putchar(byte);
          } else {
            serial_puts(".");
          }
        }
      }

      serial_printf("\n%lx: ", ((uintptr_t)heap) + i);
    }
    
    uint8_t* byte = (uint8_t*)heap + i;
    if(*byte < 16) {
      serial_printf("0%x ", *byte);
    } else {
      serial_printf("%x ", *byte);
    }
  }
  serial_printf("\n");

}

void debug_heap(heap_node_p heap) {
#ifndef MENIOS_NO_DEBUG
  disable_interrupts();
  serial_printf("debug_heap: %p\n", heap);
  while(heap) {
    serial_printf("heap @ %p - ", heap);
    serial_printf("heap->magic: %s(%lx) - ", heap->magic == HEAP_MAGIC ? "OK " : "BAD", heap->magic);
    serial_printf("heap->status: %s(%d) - ", heap->status == HEAP_FREE ? "FREE" : "USED", heap->status);
    serial_printf("heap->data: %p - ", heap->data);
    serial_printf("heap->next: %p - ", heap->next ? heap->next : NULL);
    serial_printf("heap->size: %u\n", heap->size);

    heap = (heap_node_p)heap->next;
  }
  enable_interrupts();
#endif
}

static inline size_t align_down(size_t value, size_t alignment) {
  return value & ~(alignment - 1);
}

static inline size_t align_up(size_t value, size_t alignment) {
  return (value + (alignment - 1)) & ~(alignment - 1);
}

static void heap_record_allocation(void* ptr, size_t requested, size_t actual, uintptr_t caller);

#include "slab_internal.h"

#ifdef MENIOS_KERNEL_SLAB
static object_cache_t small_caches[3];

static object_cache_t* heap_size_class(size_t bytes) {
  for(size_t i = 0; i < 3; ++i) {
    if(bytes <= small_caches[i].stride) return &small_caches[i];
  }
  return NULL;
}

static bool heap_generic_cache(const object_cache_t* cache) {
  return cache == &small_caches[0] || cache == &small_caches[1] || cache == &small_caches[2];
}
#endif

static heap_region_t* heap_allocate_region_entry(void) {
  for(size_t idx = 0; idx < HEAP_REGION_CAP; idx++) {
    if(!heap_region_used[idx]) {
      heap_region_used[idx] = true;
      heap_region_entries[idx].next = NULL;
      return &heap_region_entries[idx];
    }
  }

  return NULL;
}

static void heap_free_region_entry(heap_region_t* region) {
  for(size_t idx = 0; idx < HEAP_REGION_CAP; idx++) {
    if(&heap_region_entries[idx] == region) {
      heap_region_used[idx] = false;
      heap_region_entries[idx] = (heap_region_t){0};
      return;
    }
  }
}

static void heap_reset_regions(void) {
  memset(heap_region_used, 0, sizeof(heap_region_used));
  heap_regions_head = NULL;
  heap_regions_tail = NULL;
}

static void heap_virtual_reset(void) {
  memset(heap_vrange_used, 0, sizeof(heap_vrange_used));
  heap_vrange_head = NULL;
}

static heap_vrange_t* heap_vrange_alloc(void) {
  for(size_t idx = 0; idx < HEAP_REGION_CAP; ++idx) {
    if(!heap_vrange_used[idx]) {
      heap_vrange_used[idx] = true;
      heap_vrange_entries[idx].next = NULL;
      return &heap_vrange_entries[idx];
    }
  }
  serial_printf("heap_virtual: descriptor pool exhausted\n");
  return NULL;
}

static void heap_vrange_free(heap_vrange_t* entry) {
  if(entry == NULL) {
    return;
  }
  size_t idx = (size_t)(entry - heap_vrange_entries);
  if(idx < HEAP_REGION_CAP) {
    heap_vrange_used[idx] = false;
    heap_vrange_entries[idx].next = NULL;
  }
}

static void heap_virtual_release(virt_addr_t base, size_t bytes) {
  if(bytes == 0) {
    return;
  }

  virt_addr_t start = base;
  (void)start;

  heap_vrange_t* prev = NULL;
  heap_vrange_t* curr = heap_vrange_head;

  while(curr && curr->base < start) {
    prev = curr;
    curr = curr->next;
  }

  heap_vrange_t* target = NULL;

  if(prev && prev->base + prev->size == start) {
    prev->size += bytes;
    target = prev;
  } else {
    heap_vrange_t* entry = heap_vrange_alloc();
    if(entry == NULL) {
      return;
    }
    entry->base = start;
    entry->size = bytes;
    entry->next = curr;
    if(prev) {
      prev->next = entry;
    } else {
      heap_vrange_head = entry;
    }
    target = entry;
  }

  while(target->next && (target->base + target->size) == target->next->base) {
    heap_vrange_t* next = target->next;
    target->size += next->size;
    target->next = next->next;
    heap_vrange_free(next);
  }
}

static bool heap_virtual_acquire(size_t bytes, virt_addr_t* out, bool* used_free) {
  if(bytes == 0 || bytes > KHEAP_SIZE || out == NULL || used_free == NULL) {
    return false;
  }

  heap_vrange_t* prev = NULL;
  heap_vrange_t* curr = heap_vrange_head;

  while(curr) {
    if(curr->size >= bytes) {
      virt_addr_t base = curr->base;
      if(curr->size == bytes) {
        if(prev) {
          prev->next = curr->next;
        } else {
          heap_vrange_head = curr->next;
        }
        heap_vrange_free(curr);
      } else {
        curr->base += bytes;
        curr->size -= bytes;
      }
      *used_free = true;
      *out = base;
      return true;
    }
    prev = curr;
    curr = curr->next;
  }

  if(heap_next_vaddr > KHEAP_LIMIT || bytes > KHEAP_LIMIT - heap_next_vaddr) {
    return false;
  }

  *used_free = false;
  *out = heap_next_vaddr;
  return true;
}

static heap_region_t* heap_register_region(heap_node_p base,
                                           size_t size_bytes,
                                           size_t page_count,
                                           bool managed) {
  heap_region_t* region = heap_allocate_region_entry();

  if(region == NULL) {
    serial_printf("heap_register_region: descriptor pool exhausted\n");
    return NULL;
  }

  region->base = base;
  region->size_bytes = size_bytes;
  region->page_count = page_count;
  region->managed = managed;
  region->next = NULL;

  if(heap_regions_tail) {
    heap_regions_tail->next = region;
  } else {
    heap_regions_head = region;
  }

  heap_regions_tail = region;

  return region;
}

static void heap_unregister_region(heap_region_t* region) {
  if(region == NULL) {
    return;
  }

  heap_region_t* prev = NULL;
  heap_region_t* cursor = heap_regions_head;

  while(cursor) {
    if(cursor == region) {
      if(prev) {
        prev->next = cursor->next;
      } else {
        heap_regions_head = cursor->next;
      }

      if(heap_regions_tail == cursor) {
        heap_regions_tail = prev;
      }

      heap_free_region_entry(cursor);
      return;
    }

    prev = cursor;
    cursor = cursor->next;
  }
}

static heap_region_t* heap_region_from_node(heap_node_p node) {
  uintptr_t address = (uintptr_t)node;
  heap_region_t* region = heap_regions_head;

  while(region) {
    uintptr_t base = (uintptr_t)region->base;
    uintptr_t limit = base + region->size_bytes;

    if(address >= base && address < limit) {
      return region;
    }

    region = region->next;
  }

  return NULL;
}

static bool nodes_are_contiguous(heap_node_p left, heap_node_p right) {
  if(left == NULL || right == NULL) {
    return false;
  }

  uintptr_t expected = (uintptr_t)left + HEAP_HEADER_SIZE + left->size;
  if(expected != (uintptr_t)right) {
    return false;
  }

  // Adjacent mappings retain separate ownership and must be releasable alone.
  heap_region_t* region = heap_region_from_node(left);
  return region != NULL && (uintptr_t)right < (uintptr_t)region->base + region->size_bytes;
}

// Validate the mapped range before reading a caller-supplied header address.
// Full membership checks are optional because they traverse the allocation list.
static heap_node_p heap_validate_pointer(void* ptr) {
  uintptr_t address = (uintptr_t)ptr;
  if(address < HEAP_HEADER_SIZE || address % HEAP_ALIGNMENT != 0) {
    return NULL;
  }
  heap_node_p node = (heap_node_p)(address - HEAP_HEADER_SIZE);
  heap_region_t* region = heap_region_from_node(node);
  if(region == NULL || address > (uintptr_t)region->base + region->size_bytes) {
    return NULL;
  }
#ifdef MENIOS_HEAP_VERIFY_POINTERS
  heap_node_p entry = heap;
  while(entry != NULL && entry != node) {
    entry = entry->next;
  }
  if(entry == NULL) {
    return NULL;
  }
#endif
  if(node->magic != HEAP_MAGIC || (node->status != HEAP_USED && node->status != HEAP_FREE)) {
    return NULL;
  }
  if(node->size > (uintptr_t)region->base + region->size_bytes - address) {
    return NULL;
  }
  return node;
}

static void heap_report_invalid(heap_diagnostic_kind_t kind, void* ptr, uintptr_t caller) {
  uint64_t* counter = kind == HEAP_DIAG_DOUBLE_FREE ? &heap_diagnostics.double_frees :
                      kind == HEAP_DIAG_INVALID_REALLOC ? &heap_diagnostics.invalid_reallocs :
                      &heap_diagnostics.invalid_frees;
  ++*counter;
  heap_diagnostics.last_pointer = (uintptr_t)ptr;
  heap_diagnostics.last_caller = caller;
  heap_diagnostics.last_kind = kind;
  // Log attempts 1, 2, 4, 8, ...; repeated misuse must not flood the serial port.
  if((*counter & (*counter - 1)) == 0) {
    serial_printf("heap: rejected operation=%u ptr=%p caller=%lx count=%llu\n",
                  (unsigned)kind, ptr, (unsigned long)caller, (unsigned long long)*counter);
  }
  heap_set_errno(EINVAL);
}

static size_t heap_calculate_free_bytes(void) {
  size_t free_bytes = 0;
  heap_node_p cursor = heap;

  while(cursor) {
    if(cursor->magic == HEAP_MAGIC && cursor->status == HEAP_FREE) {
      free_bytes += cursor->size;
    }
    cursor = cursor->next;
  }

  return free_bytes;
}

static bool heap_region_contains_other_nodes(heap_region_t* region,
                                             heap_node_p excluded) {
  if(region == NULL) {
    return false;
  }

  uintptr_t base = (uintptr_t)region->base;
  uintptr_t limit = base + region->size_bytes;

  heap_node_p cursor = heap;

  while(cursor) {
    uintptr_t address = (uintptr_t)cursor;
    if(cursor != excluded && address >= base && address < limit) {
      return true;
    }
    cursor = cursor->next;
  }

  return false;
}

static void heap_release_region_if_unused(heap_node_p node) {
  heap_region_t* region = heap_region_from_node(node);

  if(region == NULL || !region->managed) {
    return;
  }

  if(node->status != HEAP_FREE) {
    return;
  }

  if((uintptr_t)node != (uintptr_t)region->base) {
    return;
  }

  if(node->size + HEAP_HEADER_SIZE != region->size_bytes) {
    return;
  }

  if(heap_region_contains_other_nodes(region, node)) {
    return;
  }

  heap_node_p prev = node->prev;
  heap_node_p next = node->next;

  if(prev) {
    prev->next = next;
  } else {
    heap = next;
    if(heap != NULL) {
      heap->prev = NULL;
    }
  }

  if(next != NULL) {
    next->prev = prev;
  }

  if(heap_tail == node) {
    heap_tail = prev;
  }

  node->prev = NULL;
  node->next = NULL;

  virt_addr_t base = (virt_addr_t)region->base;
  HEAP_MEASURE(alloc_count(&metrics.counts.retires));
  heap_release_pages(base, region->page_count);
  heap_unregister_region(region);
}

static bool heap_grow(size_t minimum_size) {
  if(minimum_size > KHEAP_SIZE) {
    return false;
  }
  size_t requested = minimum_size ? minimum_size : PAGE_SIZE;
  requested = align_up(requested, PAGE_SIZE);

  size_t page_count = requested / PAGE_SIZE;
  if(page_count < HEAP_MINIMUM_PAGES) {
    page_count = HEAP_MINIMUM_PAGES;
    requested = page_count * PAGE_SIZE;
  }

  void* base_address = heap_acquire_pages(page_count);
  if(!base_address) return false;

  memset(base_address, 0, requested);

  heap_node_p node = (heap_node_p)base_address;
  node->magic = HEAP_MAGIC;
  node->size = requested - HEAP_HEADER_SIZE;
  node->next = NULL;
  node->prev = NULL;
  node->status = HEAP_FREE;

  heap_node_p previous_tail = heap_tail;

  if(heap == NULL) {
    heap = node;
  }

  if(previous_tail) {
    previous_tail->next = node;
    node->prev = previous_tail;
  } else {
    node->prev = NULL;
  }

  heap_tail = node;

  if(heap_register_region(node, requested, page_count, true) == NULL) {
    serial_printf("heap_grow: failed to register region\n");

    if(previous_tail) {
      previous_tail->next = NULL;
      heap_tail = previous_tail;
    } else {
      heap = NULL;
      heap_tail = NULL;
    }

    node->prev = NULL;
    node->next = NULL;

    heap_release_pages((virt_addr_t)node, page_count);
    // Unmapping already releases each frame through the PMM.
    return false;
  }

  HEAP_MEASURE(alloc_count(&metrics.counts.grows));
  return true;
}

static void heap_split_node(heap_node_p node, size_t requested_size) {
  size_t available = node->size;

  if(available >= requested_size + HEAP_HEADER_SIZE + HEAP_ALIGNMENT) {
    heap_node_p old_next = node->next;
    heap_node_p next = (heap_node_p)(((uintptr_t)node) + HEAP_HEADER_SIZE + requested_size);
    next->magic = HEAP_MAGIC;
    next->size = available - requested_size - HEAP_HEADER_SIZE;
    next->status = HEAP_FREE;
    next->next = old_next;
    next->prev = node;
    if(old_next != NULL) {
      old_next->prev = next;
    }

    node->size = requested_size;
    node->next = next;

    if(heap_tail == node) {
      heap_tail = next;
    }
  } else {
    node->size = available;
  }

  node->status = HEAP_USED;
}

static heap_node_p heap_find_suitable_node(size_t size) {
  heap_node_p candidate = heap;

  while(candidate) {
    HEAP_MEASURE(alloc_count(&metrics.scan_steps));
    if(candidate->magic != HEAP_MAGIC) {
      serial_printf("heap_find_suitable_node: corrupted node at %p\n", candidate);
      return NULL;
    }

    if(candidate->status == HEAP_FREE && candidate->size >= size) {
      return candidate;
    }

    candidate = candidate->next;
  }

  return NULL;
}

static void heap_set_errno(int err) {
  if(current) {
    current->err_no = err;
  }
}

void heap_initialize(void* addr, size_t size) {
  heap_reset_lock();
  memset(&heap_diagnostics, 0, sizeof(heap_diagnostics));
  memset(&heap_profiler, 0, sizeof(heap_profiler));
  HEAP_MEASURE(memset(&metrics, 0, sizeof(metrics)));
  heap_freed = false;
  heap_released_pages = 0;
  page_ranges = 0;
  memset(slab_index, 0, sizeof(slab_index));
  slab_page_count = slab_live_count = slab_slot_bytes = slab_capacity_bytes = 0;
#ifdef MENIOS_KERNEL_SLAB
  memset(small_caches, 0, sizeof(small_caches));
  for(size_t i = 0; i < 3; ++i) object_cache_init(&small_caches[i], 16u << i, HEAP_ALIGNMENT);
#endif
  heap = NULL;
  heap_tail = NULL;
  heap_reset_regions();

  if(addr != NULL) {
    uintptr_t base = (uintptr_t)addr;
    size_t aligned_size = align_down(size, PAGE_SIZE);

    if(aligned_size < PAGE_SIZE) {
      serial_printf("heap_initialize: region too small (%lu)\n", size);
      return;
    }

    heap_node_p node = (heap_node_p)base;
    memset(node, 0, aligned_size);
    node->magic = HEAP_MAGIC;
    node->size = aligned_size - HEAP_HEADER_SIZE;
    node->status = HEAP_FREE;
    node->next = NULL;
    node->prev = NULL;

    heap = node;
    heap_tail = node;

    if(heap_register_region(node, aligned_size, aligned_size / PAGE_SIZE, false) == NULL) {
      serial_printf("heap_initialize: failed to register static region\n");
    }

    serial_printf("Heap initialized at %p with size %ld\n", addr, (long)aligned_size);
    return;
  }

  if(size == 0) {
    size = PAGE_SIZE * HEAP_MINIMUM_PAGES;
  }

  if(!heap_grow(size)) {
    serial_printf("heap_initialize: unable to reserve %lu bytes\n", size);
  } else {
    serial_printf("Heap initialized dynamically (%lu bytes)\n", align_up(size, PAGE_SIZE));
  }
}

HEAP_INSPECT_RESULT inspect_heap(uint32_t node_index, heap_node_p* node) {
  if(heap == NULL) {
    return HEAP_INSPECT_INVALID_INDEX;
  }

  *node = heap;
  uint32_t i = 0;

  while(i < node_index && *node && (*node)->magic == HEAP_MAGIC) {
    (*node) = (*node)->next;
    i++;
  }

  if(!(*node)) {
    printf("Node not found\n");
    return HEAP_INSPECT_INVALID_INDEX;
  }

  if((*node)->magic != HEAP_MAGIC) {
    printf("Corrupted node\n");
    return HEAP_INSPECT_CORRUPTED;
  }

  return HEAP_INSPECT_OK;
}

static void heap_record_allocation(void* ptr, size_t requested, size_t actual, uintptr_t caller) {
  HEAP_MEASURE(alloc_count(&metrics.counts.allocs);
               metrics.counts.live_requested += requested; metrics.block_bytes += actual;
               heap_peak(&metrics.counts.peak_requested, metrics.counts.live_requested);
               heap_peak(&metrics.counts.peak_block_bytes, metrics.block_bytes);
               alloc_observe(&metrics.scan, metrics.scan_steps);
               alloc_observe(&metrics.alloc_ticks, alloc_ticks() - metrics.lock_start));
  menios_profile_add(&heap_profiler, ptr, requested, caller);
}

/**
 * Returns null if size == 0 or if there's no memory
 */
static void* heap_allocate(size_t size, uintptr_t caller) {
  size_t requested = size;
#ifdef MENIOS_ALLOC_PROFILE
  if(size == 0 || size > KHEAP_SIZE - HEAP_HEADER_SIZE) {
    uint64_t flags = heap_lock_acquire();
    alloc_count(&metrics.counts.failures);
    heap_lock_release(flags);
  }
#endif
  if(size == 0) {
    serial_printf("kmalloc: size is 0\n");
    return NULL;
  }

  // Bound the payload before either alignment or header addition can wrap.
  if(size > KHEAP_SIZE - HEAP_HEADER_SIZE) {
    heap_set_errno(ENOMEM);
    return NULL;
  }
  size = align_up(size, HEAP_ALIGNMENT);

  uint64_t irq_flags = heap_lock_acquire();

  HEAP_MEASURE(metrics.scan_steps = 0);
#ifdef MENIOS_KERNEL_SLAB
  object_cache_t* cache = heap_size_class(size);
  if(cache) {
    void* ptr = slab_alloc_locked(cache, requested);
    if(ptr) {
      heap_record_allocation(ptr, requested, cache->stride, caller);
      heap_lock_release(irq_flags);
      return ptr;
    }
  }
#endif
  heap_node_p node = heap_find_suitable_node(size);

  if(node == NULL) {
    if(!heap_grow(size + HEAP_HEADER_SIZE)) {
      serial_printf("kmalloc: failed to grow heap (need %lu bytes, have %lu)\n",
        size,
        heap_calculate_free_bytes());
      heap_set_errno(ENOMEM);
      HEAP_MEASURE(alloc_count(&metrics.counts.failures); alloc_observe(&metrics.scan, metrics.scan_steps));
      heap_lock_release(irq_flags);
      return NULL;
    }

    node = heap_find_suitable_node(size);

    if(node == NULL) {
      serial_printf("kmalloc: no block even after grow\n");
      heap_set_errno(ENOMEM);
      HEAP_MEASURE(alloc_count(&metrics.counts.failures); alloc_observe(&metrics.scan, metrics.scan_steps));
      heap_lock_release(irq_flags);
      return NULL;
    }
  }

  heap_split_node(node, size);
  HEAP_MEASURE(node->requested = requested);
  heap_record_allocation(node->data, requested, node->size + HEAP_HEADER_SIZE, caller);

  heap_lock_release(irq_flags);

  return (void*)node->data;
}

void* kmalloc(size_t size) {
  return heap_allocate(size, (uintptr_t)__builtin_return_address(0));
}

void* kcalloc(size_t nelem, size_t elsize) {
  if(nelem == 0 || elsize == 0) {
    return NULL;
  }

  if(elsize != 0 && nelem > ((size_t)-1) / elsize) {
    heap_set_errno(ENOMEM);
    return NULL;
  }

  size_t total = nelem * elsize;
  void* ptr = heap_allocate(total, (uintptr_t)__builtin_return_address(0));

  if(ptr) {
    memzero(ptr, total);
  }

  return ptr;
}

void* krealloc(void* ptr, size_t size) {
#ifdef MENIOS_ALLOC_PROFILE
  uint64_t count_flags = heap_lock_acquire();
  alloc_count(&metrics.counts.reallocs);
  heap_lock_release(count_flags);
#endif
  if(ptr == NULL) {
    return heap_allocate(size, (uintptr_t)__builtin_return_address(0));
  }

  if(size == 0) {
    kfree(ptr);
    return NULL;
  }

  heap_node_p node;
  size_t old_size = 0;

  uint64_t irq_flags = heap_lock_acquire();

#ifdef MENIOS_ALLOC_PROFILE
  uint32_t* first_fit_request = NULL;
#endif
#ifdef MENIOS_KERNEL_SLAB
  slab_page_t* page = slab_lookup(ptr);
  int slot = page ? slab_slot(page, ptr) : -1;
  if(page) {
    if(!heap_generic_cache(page->cache) || !slab_allocated(page, slot)) {
      heap_report_invalid(HEAP_DIAG_INVALID_REALLOC, ptr, (uintptr_t)__builtin_return_address(0));
      heap_lock_release(irq_flags);
      return NULL;
    }
    old_size = page->cache->stride;
    HEAP_MEASURE(if(size <= old_size) {
      metrics.counts.live_requested -= page->requested[slot]; page->requested[slot] = size;
    });
  } else
#endif
  {
    node = heap_validate_pointer(ptr);
    if(node == NULL || node->status != HEAP_USED) {
      heap_report_invalid(HEAP_DIAG_INVALID_REALLOC, ptr, (uintptr_t)__builtin_return_address(0));
      heap_lock_release(irq_flags);
      return NULL;
    }
    old_size = node->size;
    HEAP_MEASURE(first_fit_request = &node->requested);
  }
  if(size <= old_size) {
    HEAP_MEASURE(if(first_fit_request) {
                   metrics.counts.live_requested -= *first_fit_request; *first_fit_request = size;
                 }
                 metrics.counts.live_requested += size;
                 heap_peak(&metrics.counts.peak_requested, metrics.counts.live_requested));
    menios_profile_add(&heap_profiler, ptr, size, (uintptr_t)__builtin_return_address(0));
  }
  heap_lock_release(irq_flags);

  if(size <= old_size) {
    return ptr;
  }

  void* new_ptr = heap_allocate(size, (uintptr_t)__builtin_return_address(0));

  if(new_ptr == NULL) {
    return NULL;
  }

  memcpy(new_ptr, ptr, old_size);
  kfree(ptr);

  return new_ptr;
}

static void heap_merge_forward(heap_node_p node) {
  while(node->next && node->next->status == HEAP_FREE && nodes_are_contiguous(node, node->next)) {
    heap_node_p next = node->next;
    node->size += next->size + HEAP_HEADER_SIZE;
    node->next = next->next;
    if(node->next != NULL) {
      node->next->prev = node;
    }

    if(heap_tail == next) {
      heap_tail = node;
    }
  }
}

void kfree(void* ptr) {
  if(ptr == NULL) {
    return;
  }

  uint64_t irq_flags = heap_lock_acquire();
#ifdef MENIOS_KERNEL_SLAB
  slab_page_t* page = slab_lookup(ptr);
  if(page) {
    int slot = slab_slot(page, ptr);
    if(!heap_generic_cache(page->cache) || slot < 0) {
      heap_report_invalid(HEAP_DIAG_INVALID_FREE, ptr, (uintptr_t)__builtin_return_address(0));
    } else if(!slab_allocated(page, slot)) {
      heap_report_invalid(HEAP_DIAG_DOUBLE_FREE, ptr, (uintptr_t)__builtin_return_address(0));
    } else {
      HEAP_MEASURE(alloc_count(&metrics.counts.frees); metrics.counts.live_requested -= page->requested[slot];
                   metrics.block_bytes -= page->cache->stride);
      menios_profile_remove(&heap_profiler, ptr);
      slab_free_locked(page, (unsigned)slot);
      HEAP_MEASURE(alloc_observe(&metrics.free_ticks, alloc_ticks() - metrics.lock_start));
    }
    heap_lock_release(irq_flags);
    return;
  }
#endif
  heap_node_p node = heap_validate_pointer(ptr);

  if(node == NULL) {
    heap_report_invalid(HEAP_DIAG_INVALID_FREE, ptr, (uintptr_t)__builtin_return_address(0));
    heap_lock_release(irq_flags);
    return;
  }

  if(node->status == HEAP_FREE) {
    heap_report_invalid(HEAP_DIAG_DOUBLE_FREE, ptr, (uintptr_t)__builtin_return_address(0));
    heap_lock_release(irq_flags);
    return;
  }

  HEAP_MEASURE(alloc_count(&metrics.counts.frees); metrics.counts.live_requested -= node->requested;
               metrics.block_bytes -= node->size + HEAP_HEADER_SIZE);
  menios_profile_remove(&heap_profiler, ptr);
  node->status = HEAP_FREE;
  heap_freed = true;

  heap_node_p prev = node->prev;

  if(prev && prev->status == HEAP_FREE && nodes_are_contiguous(prev, node)) {
    prev->size += node->size + HEAP_HEADER_SIZE;
    prev->next = node->next;
    if(node->next != NULL) {
      node->next->prev = prev;
    }
    if(heap_tail == node) {
      heap_tail = prev;
    }
    node = prev;
  }

  heap_merge_forward(node);
  if(node->next != NULL) {
    node->next->prev = node;
  }
  heap_release_region_if_unused(node);
  HEAP_MEASURE(alloc_observe(&metrics.free_ticks, alloc_ticks() - metrics.lock_start));

  heap_lock_release(irq_flags);
}

void heap_compactor() {
  serial_printf("heap_compactor: initing\n");
  uint64_t irq_flags = heap_lock_acquire();

#ifdef MENIOS_KERNEL_SLAB
  for(size_t i = 0; i < 3; ++i) {
    if(small_caches[i].spare) slab_retire(small_caches[i].spare);
  }
#endif
  if(!heap_freed) {
    heap_lock_release(irq_flags);
    serial_printf("heap_compactor: nothing to do here.\n");
    return;
  }

  heap_node_p node = heap;

  while(node) {
    if(node->status == HEAP_FREE) {
      heap_merge_forward(node);
      serial_printf("heap_compactor: Compacted @ %p.\n", node);
    }

    node = node->next;
  }

  heap_freed = false;
  heap_lock_release(irq_flags);
  serial_printf("heap_compactor: leaving.\n");
}

heap_diagnostics_t heap_get_diagnostics(void) {
  uint64_t flags = heap_lock_acquire();
  heap_diagnostics_t result = heap_diagnostics;
  heap_lock_release(flags);
  return result;
}

int heap_profile_snapshot(menios_alloc_profile_t* summary, menios_alloc_record_t* records, size_t capacity) {
  if(summary == NULL || (capacity != 0 && records == NULL)) {
    return -EINVAL;
  }
  uint64_t flags = heap_lock_acquire();
  int copied = menios_profile_copy(&heap_profiler, summary, records, capacity);
  heap_lock_release(flags);
  return copied;
}

heap_stats_t heap_get_stats(void) {
  heap_stats_t stats = { .reserved_bytes = KHEAP_SIZE };

  uint64_t irq_flags = heap_lock_acquire();

  heap_region_t* region = heap_regions_head;

  stats.released_pages = heap_released_pages;
  while(region) {
    if(region->managed) { stats.committed_bytes += region->page_count * PAGE_SIZE; }
    if(region->size_bytes > HEAP_HEADER_SIZE) {
      stats.total_bytes += region->size_bytes - HEAP_HEADER_SIZE;
    }
    stats.region_count++;
    region = region->next;
  }

  heap_node_p cursor = heap;

  while(cursor) {
    if(cursor->magic == HEAP_MAGIC && cursor->status == HEAP_FREE) {
      stats.free_bytes += cursor->size;
    }

    cursor = cursor->next;
  }

  stats.slab_pages = slab_page_count;
  stats.slab_live = slab_live_count;
  stats.slab_used_bytes = slab_slot_bytes;
  stats.slab_capacity = slab_capacity_bytes;
  stats.committed_bytes += slab_page_count * PAGE_SIZE;
  stats.total_bytes += slab_capacity_bytes;
  stats.free_bytes += slab_capacity_bytes - slab_slot_bytes;
  if(stats.total_bytes >= stats.free_bytes) {
    stats.used_bytes = stats.total_bytes - stats.free_bytes;
  } else {
    stats.used_bytes = 0;
  }

  heap_lock_release(irq_flags);

  return stats;
}

#ifdef MENIOS_HOST_TEST
static size_t heap_virtual_free_range_count(void) {
  size_t count = 0;
  heap_vrange_t* cursor = heap_vrange_head;
  while(cursor) {
    ++count;
    cursor = cursor->next;
  }
  return count;
}

void __kmalloc_debug_reset_virtual(void) {
  heap_virtual_reset();
  heap_next_vaddr = KHEAP_BASE;
}

bool __kmalloc_debug_reserve_range(size_t bytes, virt_addr_t* out_vaddr) {
  bool used_free = false;
  virt_addr_t base;
  if(!heap_virtual_acquire(bytes, &base, &used_free)) {
    return false;
  }
  if(!used_free) {
    heap_next_vaddr += bytes;
  }
  if(out_vaddr != NULL) {
    *out_vaddr = base;
  }
  return true;
}

void __kmalloc_debug_release_range(virt_addr_t base, size_t bytes) {
  heap_virtual_release(base, bytes);
}

size_t __kmalloc_debug_free_range_count(void) {
  return heap_virtual_free_range_count();
}

virt_addr_t __kmalloc_debug_next_vaddr(void) {
  return heap_next_vaddr;
}
#endif

#ifdef MENIOS_ALLOC_PROFILE
void heap_metrics_snapshot(heap_metrics_t* out) {
  uint64_t flags = heap_lock_acquire();
  *out = metrics.counts;
  out->scan = alloc_summary(&metrics.scan);
  out->alloc_ticks = alloc_summary(&metrics.alloc_ticks);
  out->free_ticks = alloc_summary(&metrics.free_ticks);
  out->wait_ticks = alloc_summary(&metrics.wait_ticks);
  out->irq_ticks = alloc_summary(&metrics.irq_ticks);
  for(heap_node_p n = heap; n; n = n->next) {
    if(n->status == HEAP_FREE) {
      ++out->free_blocks;
      heap_peak(&out->largest_free, n->size);
    }
  }
  heap_lock_release(flags);
}
#endif
