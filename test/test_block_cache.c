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
  reads++;
  if(fail_read) { return false; }
  memcpy(out, disk[lba], 512);
  return true;
}
static bool write_disk(block_device_t* dev, uint64_t lba, const void* data, size_t count) {
  (void)dev;
  (void)count;
  writes++;
  if(fail_write) { return false; }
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
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_failed_eviction_retains_dirty_data_until_retry);
  return UNITY_END();
}
