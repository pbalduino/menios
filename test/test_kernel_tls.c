#include "unity.h"
#include "host_sync.h"
#include <kernel/proc.h>

// Model the scheduler's current task separately on each host thread.
static _Thread_local proc_info_p host_current;
#define current host_current
#include "../src/kernel/proc/tls.c"
#undef current

uint64_t interrupts_save_disable(void) { return 0; }
void interrupts_restore(uint64_t flags) { (void)flags; }
void setUp(void) {}
void tearDown(void) {}

enum { WORKERS = 4 };
static struct worker {
  proc_info_t task;
  bool failed;
  unsigned destroyed;
} workers[WORKERS];
static unsigned arrived;
static ktls_key_t shared;
static void* barrier_lock;
static void* barrier_cond;

static void destroy(void* value) {
  struct worker* w = value;
  if(ktls_free(shared) != -EBUSY) { w->failed = true; }
  ++w->destroyed;
}

static void* run(void* arg) {
  struct worker* w = arg;
  host_current = &w->task;
  if(ktls_set(shared, w)) { w->failed = true; }
  host_lock(barrier_lock);
  ++arrived;
  host_broadcast(barrier_cond);
  while(arrived < WORKERS) { host_wait(barrier_cond, barrier_lock); }
  host_unlock(barrier_lock);

  for(unsigned i = 0; i < 2000; ++i) {
    ktls_key_t local;
    if(ktls_get(shared) != w || ktls_alloc(&local, NULL) || ktls_set(local,w) ||
       ktls_get(local) != w || ktls_free(local) != -EBUSY || ktls_set(local,NULL) ||
       ktls_free(local) || ktls_get(local)) {
      w->failed = true;
      break;
    }
  }
  ktls_cleanup(host_current);
  return NULL;
}

static void test_concurrent_task_bindings_and_registry_reuse(void) {
  void* threads[WORKERS];
  barrier_lock = host_mutex_create();
  barrier_cond = host_cond_create();
  TEST_ASSERT_EQUAL_INT(0, ktls_alloc(&shared,destroy));
  for(unsigned i = 0; i < WORKERS; ++i) { threads[i] = host_start(run, &workers[i]); }
  for(unsigned i = 0; i < WORKERS; ++i) { host_join(threads[i]); }
  host_cond_destroy(barrier_cond);
  host_mutex_destroy(barrier_lock);
  for(unsigned i = 0; i < WORKERS; ++i) {
    TEST_ASSERT_FALSE(workers[i].failed);
    TEST_ASSERT_EQUAL_UINT(1, workers[i].destroyed);
  }
  TEST_ASSERT_EQUAL_INT(0, ktls_free(shared));
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_concurrent_task_bindings_and_registry_reuse);
  return UNITY_END();
}
