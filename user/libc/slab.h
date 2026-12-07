#ifndef MENIOS_USER_LIBC_SLAB_H
#define MENIOS_USER_LIBC_SLAB_H

// Private to stdlib.c. Backing blocks come from the buddy allocator; objects
// have no individual headers. All list and bitmap operations hold its lock.
#define SLAB_BYTES 4096u
#define SLAB_CLASSES 7u
#define SLAB_HASH_BUCKETS 64u
#define SLAB_BITMAP_WORDS 4u

static const size_t slab_sizes[SLAB_CLASSES] = {16, 32, 64, 128, 256, 512, 1024};

typedef struct slab {
  struct slab* hash_next;
  struct slab* available_next;
  struct slab* available_prev;
  block_header_t* backing;
  uint64_t occupied[SLAB_BITMAP_WORDS];
  uint16_t class_index;
  uint16_t capacity;
  uint16_t live;
} slab_t;

static slab_t* slab_hash[SLAB_HASH_BUCKETS];
static slab_t* slab_available[SLAB_CLASSES];
static slab_t* slab_empty[SLAB_CLASSES];
static size_t slab_count;
static size_t slab_live_objects;
static size_t invalid_free_attempts;

static size_t slab_hash_index(uintptr_t page) {
  return (page / SLAB_BYTES) % SLAB_HASH_BUCKETS;
}

static uint8_t* slab_slots(slab_t* slab) {
  return (uint8_t*)slab + align_up(sizeof(*slab), DEFAULT_ALIGNMENT);
}

static slab_t* slab_lookup(void* ptr) {
  uintptr_t page = (uintptr_t)ptr & ~(uintptr_t)(SLAB_BYTES - 1);
  for(slab_t* slab = slab_hash[slab_hash_index(page)]; slab; slab = slab->hash_next) {
    if((uintptr_t)slab->backing == page) {
      return slab;
    }
  }
  return NULL;
}

static void slab_available_insert(slab_t* slab) {
  size_t index = slab->class_index;
  slab->available_prev = NULL;
  slab->available_next = slab_available[index];
  if(slab->available_next) {
    slab->available_next->available_prev = slab;
  }
  slab_available[index] = slab;
}

static void slab_available_remove(slab_t* slab) {
  if(slab->available_prev) {
    slab->available_prev->available_next = slab->available_next;
  } else {
    slab_available[slab->class_index] = slab->available_next;
  }
  if(slab->available_next) {
    slab->available_next->available_prev = slab->available_prev;
  }
  slab->available_next = slab->available_prev = NULL;
}

static void* slab_allocate(size_t size) {
#ifdef MENIOS_DISABLE_SLAB
  (void)size;
  return NULL;
#else
  size_t index = 0;
  while(index < SLAB_CLASSES && slab_sizes[index] < size) {
    index++;
  }
  if(index == SLAB_CLASSES) {
    return NULL;
  }
  allocator_lock_guard();
  slab_t* slab = slab_available[index];
  if(slab == NULL) {
    allocator_unlock_guard();
    block_header_t* backing = buddy_allocate_block(SLAB_BYTES - sizeof(block_header_t));
    if(backing == NULL) {
      return NULL;
    }
    slab = block_payload(backing);
    memset(slab, 0, sizeof(*slab));
    slab->backing = backing;
    slab->class_index = index;
    size_t overhead = sizeof(block_header_t) + align_up(sizeof(*slab), DEFAULT_ALIGNMENT);
    slab->capacity = (SLAB_BYTES - overhead) / slab_sizes[index];
    allocator_lock_guard();
    size_t bucket = slab_hash_index((uintptr_t)backing);
    slab->hash_next = slab_hash[bucket];
    slab_hash[bucket] = slab;
    slab_available_insert(slab);
    slab_count++;
  }
  for(size_t word = 0; word < SLAB_BITMAP_WORDS; word++) {
    uint64_t available = ~slab->occupied[word];
    if(available != 0) {
      size_t slot = word * 64 + (size_t)__builtin_ctzll(available);
      if(slot >= slab->capacity) {
        break;
      }
      uint64_t bit = 1ull << (slot % 64);
      slab->occupied[slot / 64] |= bit;
      slab->live++;
      slab_live_objects++;
      if(slab_empty[index] == slab) {
        slab_empty[index] = NULL;
      }
      if(slab->live == slab->capacity) {
        slab_available_remove(slab);
      }
      void* result = slab_slots(slab) + slot * slab_sizes[index];
      allocator_unlock_guard();
      return result;
    }
  }
  allocator_unlock_guard();
  return NULL;
#endif
}

static bool slab_slot_index(slab_t* slab, void* ptr, size_t* index) {
  uintptr_t start = (uintptr_t)slab_slots(slab);
  uintptr_t address = (uintptr_t)ptr;
  size_t size = slab_sizes[slab->class_index];
  if(address < start || (address - start) % size != 0) {
    return false;
  }
  *index = (address - start) / size;
  return *index < slab->capacity;
}

// Returns true when the address belongs to a slab, including rejected frees.
static bool slab_release(void* ptr) {
  allocator_lock_guard();
  slab_t* slab = slab_lookup(ptr);
  if(slab == NULL) {
    allocator_unlock_guard();
    return false;
  }
  size_t slot;
  if(!slab_slot_index(slab, ptr, &slot)) {
    invalid_free_attempts++;
    errno = EINVAL;
    allocator_unlock_guard();
    return true;
  }
  uint64_t bit = 1ull << (slot % 64);
  if((slab->occupied[slot / 64] & bit) == 0) {
    double_free_attempts++;
    errno = EINVAL;
#ifdef MENIOS_HOST_TEST
    if(buddy_debug_abort_on_double_free) {
      abort();
    }
#endif
    allocator_unlock_guard();
    return true;
  }
  if(slab->live == slab->capacity) {
    slab_available_insert(slab);
  }
  menios_profile_remove(&allocator_profiler, ptr);
  slab->occupied[slot / 64] &= ~bit;
  slab->live--;
  slab_live_objects--;
  if(slab->live != 0 || slab_empty[slab->class_index] == NULL) {
    if(slab->live == 0) {
      slab_empty[slab->class_index] = slab;
    }
    allocator_unlock_guard();
    return true;
  }
  // Keep at most one empty slab per class; return other backing blocks.
  slab_available_remove(slab);
  size_t bucket = slab_hash_index((uintptr_t)slab->backing);
  slab_t** link = &slab_hash[bucket];
  while(*link != slab) {
    link = &(*link)->hash_next;
  }
  *link = slab->hash_next;
  block_header_t* backing = slab->backing;
  slab_count--;
  allocator_unlock_guard();
  buddy_release_block(backing, false);
  return true;
}

static bool slab_usable_size(void* ptr, size_t* size) {
  allocator_lock_guard();
  slab_t* slab = slab_lookup(ptr);
  if(slab == NULL) {
    allocator_unlock_guard();
    return false;
  }
  size_t slot;
  *size = 0;
  if(slab_slot_index(slab, ptr, &slot) && (slab->occupied[slot / 64] & (1ull << (slot % 64)))) {
    *size = slab_sizes[slab->class_index];
  } else {
    errno = EINVAL;
  }
  allocator_unlock_guard();
  return true;
}

static void slab_reset(void) {
  memset(slab_hash, 0, sizeof(slab_hash));
  memset(slab_available, 0, sizeof(slab_available));
  memset(slab_empty, 0, sizeof(slab_empty));
  slab_count = slab_live_objects = invalid_free_attempts = 0;
}

#endif
