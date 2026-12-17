#include <unity.h>
#include <string.h>
#include "host_sync.h"
#include "../src/kernel/block/block_cache.c"

static void* cache_mutex;
static void* cache_cond;
static void* control;
static void* changed;
static uint8_t disk[1024][512];
static bool fail_write;
static bool fail_read;
static unsigned reads, writes, waits;
static bool pause_read, pause_write, io_entered, allow_io;
static bool fail_read_once;

static bool backend_gate(bool writing) {
  host_lock(control);
  if(writing) { writes++; } else { reads++; }
  if(writing ? pause_write : (pause_read && reads == 1)) {
    io_entered = true;
    host_broadcast(changed);
    while(!allow_io) { host_wait(changed, control); }
  }
  bool fail = writing ? fail_write : fail_read || fail_read_once;
  if(!writing) { fail_read_once = false; }
  host_unlock(control);
  return !fail;
}

int kmutex_lock(kmutex_t* mutex) {
  (void)mutex;
  host_lock(cache_mutex);
  return 0;
}
int kmutex_unlock(kmutex_t* mutex) {
  (void)mutex;
  host_unlock(cache_mutex);
  return 0;
}
void kcondvar_wait(kcondvar_t* cv, kmutex_t* mutex) {
  (void)cv;
  (void)mutex;
  host_lock(control);
  waits++;
  host_broadcast(changed);
  host_unlock(control);
  host_wait(cache_cond, cache_mutex);
}
void kcondvar_broadcast(kcondvar_t* cv) {
  (void)cv;
  host_broadcast(cache_cond);
}
static bool read_disk(block_device_t* dev, uint64_t lba, void* out, size_t count) {
  (void)dev;
  (void)count;
  if(!backend_gate(false)) { return false; }
  memcpy(out, disk[lba], 512);
  return true;
}
static bool write_disk(block_device_t* dev, uint64_t lba, const void* data, size_t count) {
  (void)dev;
  (void)count;
  if(!backend_gate(true)) { return false; }
  memcpy(disk[lba], data, 512);
  return true;
}
static const block_device_ops_t ops = {.read_blocks=read_disk, .write_blocks=write_disk};
static block_device_t device = {.block_size=512, .block_count=1024, .ops=&ops};
void setUp(void) {
  cache_mutex = host_mutex_create();
  cache_cond = host_cond_create();
  control = host_mutex_create();
  changed = host_cond_create();
  memset(disk, 0, sizeof(disk));
  fail_write = fail_read = false;
  reads = writes = waits = 0;
  pause_read = pause_write = io_entered = allow_io = fail_read_once = false;
  block_cache_initialize();
}
void tearDown(void) {
  fail_write = fail_read = false;
  block_cache_shutdown();
  host_cond_destroy(changed);
  host_mutex_destroy(control);
  host_cond_destroy(cache_cond);
  host_mutex_destroy(cache_mutex);
}
static void test_explicit_flush_retries_dirty_write(void) {
  uint64_t previous = block_device_error_seq(&device);
  buffer_head_t* buffer = bget(&device, 1);
  TEST_ASSERT_NOT_NULL(buffer);
  memset(buffer->data, 0x73, 512);
  bdirty(buffer);
  brelse(buffer);
  fail_write = true;
  TEST_ASSERT_FALSE(block_cache_flush_device(&device));
  TEST_ASSERT_TRUE(buffer->dirty);
  TEST_ASSERT_EQUAL_HEX8(0, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT64(previous + 1, block_device_error_seq(&device));
  fail_write = false;
  TEST_ASSERT_TRUE(block_cache_flush_device(&device));
  TEST_ASSERT_FALSE(buffer->dirty);
  TEST_ASSERT_EQUAL_HEX8(0x73, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT64(previous + 1, block_device_error_seq(&device));
}

static void test_failed_eviction_retains_dirty_data_until_retry(void) {
  buffer_head_t* first = bget(&device, 1);
  TEST_ASSERT_NOT_NULL(first);
  memset(first->data, 0x5a, 512);
  bdirty(first);
  brelse(first);
  fail_write = true;
  TEST_ASSERT_NULL(bread(&device, 2));
  TEST_ASSERT_EQUAL_UINT(1, bcache_dirty_count);
  TEST_ASSERT_FALSE(first->busy);
  TEST_ASSERT_EQUAL_UINT(0, first->refcount);
  TEST_ASSERT_EQUAL_PTR(first, bread(&device, 1));
  TEST_ASSERT_TRUE(first->dirty);
  TEST_ASSERT_EQUAL_HEX8(0x5a, first->data[511]);
  brelse(first);
  fail_write = false;
  buffer_head_t* next = bread(&device, 2);
  TEST_ASSERT_NOT_NULL(next);
  TEST_ASSERT_EQUAL_HEX8(0x5a, disk[1][0]);
  TEST_ASSERT_EQUAL_HEX8(0x5a, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
  brelse(next);
}
typedef struct {
  uint64_t lba;
  bool get;
  buffer_head_t* result;
  uint8_t byte;
  bool done;
} cache_job_t;

static void* acquire_job(void* opaque) {
  cache_job_t* job = opaque;
  job->result = job->get ? bget(&device, job->lba) : bread(&device, job->lba);
  if(job->result) {
    job->byte = job->result->data[511];
    brelse(job->result);
  }
  host_lock(control);
  job->done = true;
  host_broadcast(changed);
  host_unlock(control);
  return NULL;
}

static void await_io(void) {
  host_lock(control);
  while(!io_entered) { host_wait(changed, control); }
  host_unlock(control);
}
static void release_io(void) {
  host_lock(control);
  allow_io = true;
  host_broadcast(changed);
  host_unlock(control);
}

static void overlap_fill(bool second_get, bool failure) {
  memset(disk[4], 0xa5, 512);
  pause_read = true;
  fail_read_once = failure;
  cache_job_t first = {.lba=4}, second = {.lba=4, .get=second_get};
  void* one = host_start(acquire_job, &first);
  await_io();
  void* two = host_start(acquire_job, &second);
  host_lock(control);
  while(waits == 0 && !second.done) { host_wait(changed, control); }
  bool waited = waits > 0 && !second.done;
  host_unlock(control);
  release_io();
  host_join(one);
  host_join(two);
  TEST_ASSERT_TRUE(waited);
  TEST_ASSERT_NOT_NULL(second.result);
  if(failure) {
    TEST_ASSERT_NULL(first.result);
    TEST_ASSERT_EQUAL_UINT(2, reads);
  } else {
    TEST_ASSERT_EQUAL_PTR(first.result, second.result);
    TEST_ASSERT_EQUAL_UINT(1, reads);
  }
  TEST_ASSERT_EQUAL_HEX8(0xa5, second.byte);
  TEST_ASSERT_FALSE(second.result->busy);
  TEST_ASSERT_EQUAL_UINT(0, second.result->refcount);
}
static void test_overlapping_readers_share_inflight_fill(void) {
  overlap_fill(false, false);
}
static void test_bget_waits_for_existing_read_instead_of_zeroing_it(void) {
  overlap_fill(true, false);
}
static void test_failed_fill_wakes_waiter_to_retry(void) {
  overlap_fill(false, true);
}
static void test_dirty_eviction_rechecks_destination_after_unlocked_io(void) {
  buffer_head_t* dirty = bget(&device, 1);
  dirty->data[0] = 0x77;
  bdirty(dirty);
  brelse(dirty);
  pause_write = true;
  cache_job_t first = {.lba=2}, second = {.lba=2, .get=true};
  void* one = host_start(acquire_job, &first);
  await_io();
  void* two = host_start(acquire_job, &second);
  host_join(two);
  release_io();
  host_join(one);
  TEST_ASSERT_EQUAL_PTR(second.result, first.result);
  TEST_ASSERT_EQUAL_HEX8(0x77, disk[1][0]);
  TEST_ASSERT_EQUAL_UINT(0, reads);
  unsigned matches = 0;
  for(buffer_head_t* bh = bcache_hash[bcache_hash_key(&device, 2)]; bh; bh = bh->hash_next) {
    if(bh->device == &device && bh->lba == 2) { matches++; }
  }
  TEST_ASSERT_EQUAL_UINT(1, matches);
}

static void* flush_job(void* arg) {
  (void)arg;
  block_cache_flush_device(&device);
  return NULL;
}
static void await_cache_wait(void) {
  host_lock(control);
  while(waits == 0) { host_wait(changed, control); }
  host_unlock(control);
}
static void* newer_write_job(void* arg) {
  (void)arg;
  buffer_head_t* bh = bread(&device, 1);
  memset(bh->data, 0x44, 512);
  bdirty(bh);
  brelse(bh);
  return NULL;
}
static buffer_head_t* make_dirty(uint64_t lba, uint8_t value) {
  buffer_head_t* bh = bget(&device, lba);
  memset(bh->data, value, 512);
  bdirty(bh);
  return bh;
}
static void test_device_flush_waits_for_owner_to_finish_mutating(void) {
  buffer_head_t* bh = make_dirty(1, 0x11);
  void* flush = host_start(flush_job, NULL);
  await_cache_wait();
  TEST_ASSERT_EQUAL_UINT(0, writes);
  memset(bh->data, 0x22, 512);
  bdirty(bh);
  brelse(bh);
  host_join(flush);
  TEST_ASSERT_EQUAL_HEX8(0x22, disk[1][0]);
  TEST_ASSERT_EQUAL_HEX8(0x22, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
}
static void test_flush_reservation_preserves_later_dirty_generation(void) {
  brelse(make_dirty(1, 0x33));
  pause_write = true;
  void* flush = host_start(flush_job, NULL);
  await_io();
  void* writer = host_start(newer_write_job, NULL);
  await_cache_wait();
  release_io();
  host_join(flush);
  host_join(writer);
  TEST_ASSERT_EQUAL_HEX8(0x33, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT(1, bcache_dirty_count);
  block_cache_flush_device(&device);
  TEST_ASSERT_EQUAL_HEX8(0x44, disk[1][0]);
  TEST_ASSERT_EQUAL_HEX8(0x44, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
}
static void test_flush_keeps_slot_identity_until_io_completes(void) {
  buffer_head_t* original = make_dirty(1, 0x33);
  brelse(original);
  pause_write = true;
  void* flush = host_start(flush_job, NULL);
  await_io();
  buffer_head_t* other = make_dirty(2, 0x55);
  TEST_ASSERT_NOT_EQUAL(original, other);
  TEST_ASSERT_EQUAL_UINT64(1, original->lba);
  TEST_ASSERT_TRUE(original->busy);
  release_io();
  brelse(other);
  host_join(flush);
  block_cache_flush_device(&device);
  TEST_ASSERT_EQUAL_HEX8(0x33, disk[1][511]);
  TEST_ASSERT_EQUAL_HEX8(0x55, disk[2][511]);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
}
static void test_owner_bwrite_retains_ownership_and_failed_write_is_dirty(void) {
  buffer_head_t* bh = bget(&device, 1);
  memset(bh->data, 0x66, 512);
  fail_write = true;
  TEST_ASSERT_FALSE(bwrite(bh));
  TEST_ASSERT_TRUE(bh->busy);
  TEST_ASSERT_TRUE(bh->dirty);
  TEST_ASSERT_EQUAL_UINT(1, bcache_dirty_count);
  fail_write = false;
  TEST_ASSERT_TRUE(bwrite(bh));
  TEST_ASSERT_TRUE(bh->busy);
  TEST_ASSERT_EQUAL_UINT(1, bh->refcount);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
  TEST_ASSERT_EQUAL_HEX8(0x66, disk[1][511]);
  brelse(bh);
}
static void test_invalidate_and_shutdown_retain_failed_dirty_writes(void) {
  buffer_head_t* bh = make_dirty(1, 0x77);
  brelse(bh);
  fail_write = true;
  block_cache_invalidate_device(&device);
  block_cache_shutdown();
  TEST_ASSERT_TRUE(bcache_initialized);
  TEST_ASSERT_FALSE(bcache_stopping);
  TEST_ASSERT_EQUAL_PTR(bh, bread(&device, 1));
  TEST_ASSERT_TRUE(bh->dirty);
  TEST_ASSERT_EQUAL_UINT(1, bcache_dirty_count);
  TEST_ASSERT_EQUAL_HEX8(0x77, bh->data[511]);
  brelse(bh);
  fail_write = false;
  block_cache_invalidate_device(&device);
  TEST_ASSERT_EQUAL_HEX8(0x77, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
}
static void* pressure_job(void* arg) {
  bdirty(arg);
  return NULL;
}
static void test_pressure_flush_reserves_idle_victim(void) {
  buffer_head_t* held[BCACHE_DIRTY_LIMIT + 1];
  for(unsigned i = 0; i <= BCACHE_DIRTY_LIMIT; i++) {
    held[i] = bget(&device, i + 1);
    memset(held[i]->data, 0x33, 512);
    if(i < BCACHE_DIRTY_LIMIT) { bdirty(held[i]); }
  }
  brelse(held[0]);
  pause_write = true;
  void* pressure = host_start(pressure_job, held[BCACHE_DIRTY_LIMIT]);
  await_io();
  void* writer = host_start(newer_write_job, NULL);
  await_cache_wait();
  release_io();
  host_join(pressure);
  host_join(writer);
  for(unsigned i = 1; i <= BCACHE_DIRTY_LIMIT; i++) { brelse(held[i]); }
  block_cache_flush_device(&device);
  TEST_ASSERT_EQUAL_HEX8(0x44, disk[1][511]);
  TEST_ASSERT_EQUAL_UINT(0, bcache_dirty_count);
}

static void test_cache_statistics(void) {
  buffer_head_t* buffer = bread(&device, 1);
  TEST_ASSERT_NOT_NULL(buffer);
  brelse(buffer);
  buffer = bread(&device, 1);
  TEST_ASSERT_NOT_NULL(buffer);
  bdirty(buffer);
  brelse(buffer);
  fail_write = true;
  TEST_ASSERT_FALSE(block_cache_flush_device(&device));
  block_cache_stats_t stats = block_cache_get_stats();
  TEST_ASSERT_EQUAL_UINT(1, stats.dirty_buffers);
  TEST_ASSERT_EQUAL_UINT64(1, stats.write_errors);
  fail_write = false;
  TEST_ASSERT_TRUE(block_cache_flush_device(&device));
  brelse(bread(&device, 2));
  stats = block_cache_get_stats();
  TEST_ASSERT_EQUAL_UINT64(1, stats.hits);
  TEST_ASSERT_EQUAL_UINT64(2, stats.misses);
  TEST_ASSERT_EQUAL_UINT64(1, stats.evictions);
  TEST_ASSERT_EQUAL_UINT64(1, stats.writebacks);
  TEST_ASSERT_EQUAL_UINT(0, stats.dirty_buffers);
  TEST_ASSERT_EQUAL_UINT(sizeof(bcache_pool), stats.pool_bytes);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_cache_statistics);
  RUN_TEST(test_device_flush_waits_for_owner_to_finish_mutating);
  RUN_TEST(test_flush_reservation_preserves_later_dirty_generation);
  RUN_TEST(test_flush_keeps_slot_identity_until_io_completes);
  RUN_TEST(test_owner_bwrite_retains_ownership_and_failed_write_is_dirty);
  RUN_TEST(test_invalidate_and_shutdown_retain_failed_dirty_writes);
  RUN_TEST(test_pressure_flush_reserves_idle_victim);
  RUN_TEST(test_overlapping_readers_share_inflight_fill);
  RUN_TEST(test_bget_waits_for_existing_read_instead_of_zeroing_it);
  RUN_TEST(test_failed_fill_wakes_waiter_to_retry);
  RUN_TEST(test_dirty_eviction_rechecks_destination_after_unlocked_io);
  RUN_TEST(test_explicit_flush_retries_dirty_write);
  RUN_TEST(test_failed_eviction_retains_dirty_data_until_retry);
  return UNITY_END();
}
