#ifndef MENIOS_INCLUDE_KERNEL_MUTEX_H
#define MENIOS_INCLUDE_KERNEL_MUTEX_H
#include <kernel/spinlock.h>
#include <types.h>
#ifdef __cplusplus
extern "C" {
#endif

struct proc_info_t;
typedef struct kmutex_wait_node kmutex_wait_node_t;
typedef struct kmutex_stats {
  uint64_t acquisitions, contentions, timeouts, interruptions, deadlocks;
  uint64_t total_wait_us, max_wait_us, total_hold_us, max_hold_us;
  unsigned waiters, peak_waiters;
} kmutex_stats_t;

typedef struct kmutex_t {
  spinlock_t lock;
  struct proc_info_t* owner;
  kmutex_wait_node_t* waiters_head;
  kmutex_wait_node_t* waiters_tail;
  bool recursive, profile_hold_time;
  unsigned depth; // Additional acquisitions by a recursive owner.
  uint64_t acquired_us;
  kmutex_stats_t stats;
} kmutex_t;

static inline void kmutex_init(kmutex_t* mutex) {
  *mutex = (kmutex_t){0};
  spinlock_init(&mutex->lock);
}
// Enable before publishing the mutex to other tasks.
static inline void kmutex_profile_hold_time(kmutex_t* mutex) { mutex->profile_hold_time = true; }
int kmutex_init_recursive(kmutex_t* mutex);
int kmutex_lock(kmutex_t* mutex);
bool kmutex_trylock(kmutex_t* mutex);
int kmutex_lock_timeout(kmutex_t* mutex, uint64_t timeout_ms);
int kmutex_lock_interruptible(kmutex_t* mutex);
int kmutex_lock_timeout_interruptible(kmutex_t* mutex, uint64_t timeout_ms);
int kmutex_unlock(kmutex_t* mutex);
int kmutex_get_stats(kmutex_t* mutex, kmutex_stats_t* stats);

#ifdef __cplusplus
}
#endif
#endif
