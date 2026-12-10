#ifndef MENIOS_POLL_INTERNAL_H
#define MENIOS_POLL_INTERNAL_H
#include <kernel/proc.h>
#include <kernel/poll.h>
#include <kernel/spinlock.h>

typedef struct poll_waiter {
  struct poll_waiter* next;
  proc_info_p proc;
  uint64_t deadline;
  uint64_t generation;
  bool parked, done;
  int result;
} poll_waiter_t;

// Queue and subscription mutations run under poll_lock. Backend readiness
// queries and final file_unref calls must run outside it.
extern spinlock_t poll_lock;
void poll_unsubscribe_locked(poll_subscription_t* sub);
void poll_waiter_changed(void* waiter);
uint64_t poll_sequence(poll_waiter_t* waiter);
int poll_wait(poll_waiter_t* waiter, uint64_t generation);
short poll_file(file_t* file);
#endif
