#ifndef MENIOS_INCLUDE_MENIOS_ALLOC_PROFILE_INTERNAL_H
#define MENIOS_INCLUDE_MENIOS_ALLOC_PROFILE_INTERNAL_H

#include <menios/alloc_profile.h>
#include <string.h>

// Callers hold their allocator lock. This code never allocates or logs.
typedef struct {
#ifdef MENIOS_ALLOC_PROFILE
  menios_alloc_profile_t summary;
  menios_alloc_record_t records[MENIOS_PROFILE_CAPACITY];
#else
  unsigned char unused;
#endif
} menios_profiler_t;

static inline void menios_profile_add(menios_profiler_t* profiler, void* ptr, size_t bytes, uintptr_t caller) {
#ifdef MENIOS_ALLOC_PROFILE
  if(ptr == NULL) {
    return;
  }
  menios_alloc_profile_t* stats = &profiler->summary;
  stats->allocation_events++;
  size_t bucket = 0;
  size_t limit = 16;
  while(bucket < MENIOS_PROFILE_BUCKETS - 1 && bytes > limit) {
    limit *= 2;
    bucket++;
  }
  stats->size_histogram[bucket]++;
  menios_alloc_record_t* slot = NULL;
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY; i++) {
    menios_alloc_record_t* record = &profiler->records[i];
    if(record->pointer == (uintptr_t)ptr) {
      stats->tracked_live_bytes -= record->requested_bytes;
      stats->tracked_live_allocations--;
      slot = record;
      break;
    }
    if(slot == NULL && record->pointer == 0) {
      slot = record;
    }
  }
  if(slot == NULL) {
    stats->dropped_records++;
    return;
  }
  *slot = (menios_alloc_record_t){(uintptr_t)ptr, caller, bytes, stats->allocation_events};
  stats->tracked_live_allocations++;
  stats->tracked_live_bytes += bytes;
  if(stats->tracked_live_bytes > stats->peak_tracked_bytes) {
    stats->peak_tracked_bytes = stats->tracked_live_bytes;
  }
#else
  (void)profiler; (void)ptr; (void)bytes; (void)caller;
#endif
}

static inline void menios_profile_remove(menios_profiler_t* profiler, void* ptr) {
#ifdef MENIOS_ALLOC_PROFILE
  profiler->summary.free_events++;
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY; i++) {
    menios_alloc_record_t* record = &profiler->records[i];
    if(record->pointer == (uintptr_t)ptr) {
      profiler->summary.tracked_live_bytes -= record->requested_bytes;
      profiler->summary.tracked_live_allocations--;
      memset(record, 0, sizeof(*record));
      return;
    }
  }
#else
  (void)profiler; (void)ptr;
#endif
}

static inline int menios_profile_copy(menios_profiler_t* profiler, menios_alloc_profile_t* summary,
                                      menios_alloc_record_t* records, size_t capacity) {
#ifdef MENIOS_ALLOC_PROFILE
  *summary = profiler->summary;
  summary->enabled = true;
  summary->capacity = MENIOS_PROFILE_CAPACITY;
  size_t copied = 0;
  for(size_t i = 0; i < MENIOS_PROFILE_CAPACITY && copied < capacity; i++) {
    if(profiler->records[i].pointer != 0) {
      records[copied++] = profiler->records[i];
    }
  }
  return (int)copied;
#else
  (void)profiler; (void)records; (void)capacity;
  memset(summary, 0, sizeof(*summary));
  return 0;
#endif
}

#endif
