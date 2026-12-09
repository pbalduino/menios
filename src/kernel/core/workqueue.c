#include <kernel/workqueue.h>

#include <kernel/condvar.h>
#include <kernel/kernel.h>
#include <kernel/mutex.h>
#include <kernel/proc.h>
#include <kernel/spinlock.h>
#include <kernel/thread.h>

#include <errno.h>
#include <stddef.h>

#define WORKQUEUE_CAPACITY 128u

typedef struct workqueue_item {
  workqueue_class_t cls;
  workqueue_handler_t handler;
  void* ctx;
  struct workqueue_item* next;
} workqueue_item_t;

typedef struct {
  bool initialized;
  bool started;
  spinlock_t lock;
  workqueue_item_t pool[WORKQUEUE_CAPACITY];
  workqueue_item_t* free;
  workqueue_item_t* head;
  workqueue_item_t* tail;
  size_t pending_count;
  size_t active_count;
  proc_info_p waiter;
  kmutex_t wait_lock;
  kcondvar_t wait_cond;
  kthread_t worker_thread;
} workqueue_state_t;

static workqueue_state_t workqueue_state;

static uint64_t workqueue_lock(void) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&workqueue_state.lock);
  return flags;
}

static void workqueue_unlock(uint64_t flags) {
  spinlock_unlock(&workqueue_state.lock);
  interrupts_restore(flags);
}

static void workqueue_notify_idle(void) {
  kmutex_lock(&workqueue_state.wait_lock);
  kcondvar_broadcast(&workqueue_state.wait_cond);
  kmutex_unlock(&workqueue_state.wait_lock);
}

static workqueue_item_t* workqueue_take(bool wait) {
  for(;;) {
    uint64_t flags = workqueue_lock();
    workqueue_item_t* item = workqueue_state.head;
    if(item != NULL) {
      workqueue_state.head = item->next;
      if(workqueue_state.head == NULL) {
        workqueue_state.tail = NULL;
      }
      workqueue_state.pending_count--;
      workqueue_state.active_count++;
      workqueue_unlock(flags);
      return item;
    }
    if(!wait) {
      workqueue_unlock(flags);
      return NULL;
    }
    // Registration and the empty check share the IRQ-safe submit lock.
    workqueue_state.waiter = current;
    current->state = PROC_STATE_WAITING;
    proc_request_yield();
    spinlock_unlock(&workqueue_state.lock);
    while(current->state == PROC_STATE_WAITING) {
#ifndef MENIOS_HOST_TEST
      asm volatile("sti; hlt; cli" ::: "memory");
#else
      extern void workqueue_test_wait_cycle(void);
      workqueue_test_wait_cycle();
#endif
    }
    interrupts_restore(flags);
  }
}

static bool workqueue_run_one(bool wait) {
  workqueue_item_t* item = workqueue_take(wait);
  if(item == NULL) {
    return false;
  }
  item->handler(item->ctx);

  uint64_t flags = workqueue_lock();
  workqueue_state.active_count--;
  item->next = workqueue_state.free;
  workqueue_state.free = item;
  bool idle = workqueue_state.pending_count == 0 && workqueue_state.active_count == 0;
  workqueue_unlock(flags);
  if(idle) {
    workqueue_notify_idle();
  }
  return true;
}

static int workqueue_thread_main(void* arg) {
  (void)arg;
  for(;;) {
    workqueue_run_one(true);
  }
  return 0;
}

void workqueue_initialize(void) {
  if(workqueue_state.initialized) {
    return;
  }
  spinlock_init(&workqueue_state.lock);
  kmutex_init(&workqueue_state.wait_lock);
  kcondvar_init(&workqueue_state.wait_cond);
  for(size_t i = 0; i < WORKQUEUE_CAPACITY; i++) {
    workqueue_state.pool[i].next = workqueue_state.free;
    workqueue_state.free = &workqueue_state.pool[i];
  }
  workqueue_state.initialized = true;
}

void workqueue_start(void) {
  uint64_t flags = workqueue_lock();
  if(!workqueue_state.initialized || workqueue_state.started) {
    workqueue_unlock(flags);
    return;
  }
  // Publish before creation: submissions during startup stay in the queue.
  workqueue_state.started = true;
  workqueue_unlock(flags);
  if(kthread_create(&workqueue_state.worker_thread, "workqueue",
                    workqueue_thread_main, NULL) != 0) {
    flags = workqueue_lock();
    workqueue_state.started = false;
    workqueue_unlock(flags);
    workqueue_notify_idle();
  }
}

int workqueue_submit(workqueue_class_t cls, workqueue_handler_t handler, void* ctx) {
  if(!workqueue_state.initialized || handler == NULL) {
    return -EINVAL;
  }
  uint64_t flags = workqueue_lock();
  workqueue_item_t* item = workqueue_state.free;
  if(item == NULL) {
    workqueue_unlock(flags);
    return -ENOMEM;
  }
  workqueue_state.free = item->next;
  item->cls = cls;
  item->handler = handler;
  item->ctx = ctx;
  item->next = NULL;
  if(workqueue_state.tail != NULL) {
    workqueue_state.tail->next = item;
  } else {
    workqueue_state.head = item;
  }
  workqueue_state.tail = item;
  workqueue_state.pending_count++;
  proc_info_p waiter = workqueue_state.waiter;
  workqueue_state.waiter = NULL;
  if(waiter != NULL) {
    if(waiter == current) {
      waiter->state = PROC_STATE_RUNNING;
    } else {
      proc_mark_ready(waiter);
    }
  }
  workqueue_unlock(flags);
  return 0;
}

void workqueue_wait_idle(void) {
  if(!workqueue_state.initialized) {
    return;
  }
  kmutex_lock(&workqueue_state.wait_lock);
  for(;;) {
    uint64_t flags = workqueue_lock();
    bool idle = workqueue_state.pending_count == 0 && workqueue_state.active_count == 0;
    bool started = workqueue_state.started;
    workqueue_unlock(flags);
    if(idle) {
      break;
    }
    if(!started) {
      // Early ACPI initialization runs on the boot thread, before scheduling.
      kmutex_unlock(&workqueue_state.wait_lock);
      while(workqueue_run_one(false)) {
      }
      kmutex_lock(&workqueue_state.wait_lock);
    } else {
      kcondvar_wait(&workqueue_state.wait_cond, &workqueue_state.wait_lock);
    }
  }
  kmutex_unlock(&workqueue_state.wait_lock);
}
