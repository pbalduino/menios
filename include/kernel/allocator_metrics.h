#ifndef MENIOS_KERNEL_ALLOCATOR_METRICS_H
#define MENIOS_KERNEL_ALLOCATOR_METRICS_H

#include <types.h>

#ifdef MENIOS_ALLOC_PROFILE
/* Updated only under the owning allocator lock. Quantiles are bucket upper
 * bounds (1, 3, 7, ...); max always reports the observed value. */
typedef struct {
  uint64_t bins[64];
  uint64_t samples, maximum;
} alloc_distribution_t;

typedef struct {
  uint64_t samples, p50, p95, p99, maximum;
} alloc_quantiles_t;

static inline void alloc_count(uint64_t* count) {
  if(*count != UINT64_MAX) ++*count;
}

static inline void alloc_observe(alloc_distribution_t* d, uint64_t value) {
  unsigned bin = value ? 63u - (unsigned)__builtin_clzll(value) : 0;
  alloc_count(&d->bins[bin]);
  alloc_count(&d->samples);
  if(value > d->maximum) d->maximum = value;
}

static inline uint64_t alloc_percentile(const alloc_distribution_t* d, unsigned pct) {
  uint64_t rank = (d->samples / 100) * pct + ((d->samples % 100) * pct + 99) / 100;
  if(!rank) return 0;
  for(unsigned i = 0; i < 64; ++i) {
    if(rank <= d->bins[i]) {
      uint64_t upper = UINT64_MAX >> (63 - i);
      return upper < d->maximum ? upper : d->maximum;
    }
    rank -= d->bins[i];
  }
  return d->maximum;
}

static inline alloc_quantiles_t alloc_summary(const alloc_distribution_t* d) {
  return (alloc_quantiles_t){d->samples, alloc_percentile(d,50), alloc_percentile(d,95),
                             alloc_percentile(d,99), d->maximum};
}

static inline uint64_t alloc_ticks(void) {
#if defined(__x86_64__)
  uint32_t lo, hi;
  __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
  return ((uint64_t)hi << 32) | lo;
#elif defined(__aarch64__)
  uint64_t ticks;
  __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(ticks) :: "memory");
  return ticks;
#else
  return 0;
#endif
}

typedef struct {
  uint64_t allocs, frees, reallocs, failures, grows, retires;
  uint64_t live_requested, peak_requested, peak_block_bytes, peak_committed;
  uint64_t free_blocks, largest_free;
  alloc_quantiles_t scan, alloc_ticks, free_ticks, wait_ticks, irq_ticks;
} heap_metrics_t;

typedef struct {
  uint64_t failures, free_pages, largest_run, limited_requests;
  alloc_quantiles_t pages, alignment, words, bits, ticks, free_ticks;
} pmm_metrics_t;

void heap_metrics_snapshot(heap_metrics_t* out);
void pmm_metrics_snapshot(pmm_metrics_t* out, size_t alignment_pages, phys_addr_t ceiling);
#endif
#endif
