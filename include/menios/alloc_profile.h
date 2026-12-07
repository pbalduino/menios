#ifndef MENIOS_INCLUDE_MENIOS_ALLOC_PROFILE_H
#define MENIOS_INCLUDE_MENIOS_ALLOC_PROFILE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define MENIOS_PROFILE_BUCKETS 16
#define MENIOS_PROFILE_CAPACITY 256

typedef struct {
  uintptr_t pointer;
  uintptr_t caller;
  size_t requested_bytes;
  uint64_t sequence;
} menios_alloc_record_t;

typedef struct {
  bool enabled;
  size_t capacity;
  size_t tracked_live_allocations;
  size_t tracked_live_bytes;
  size_t peak_tracked_bytes;
  uint64_t allocation_events;
  uint64_t free_events;
  uint64_t dropped_records;
  // Buckets 0..14: requests <= 16 * 2^index. Bucket 15: all larger requests.
  uint64_t size_histogram[MENIOS_PROFILE_BUCKETS];
} menios_alloc_profile_t;

#endif
