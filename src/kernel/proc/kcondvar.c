#include <errno.h>
#include <stdbool.h>

#include <kernel/condvar.h>
#include <kernel/kernel.h>
#include <kernel/proc.h>
#include <kernel/spinlock.h>

static inline void kcondvar_wait_cycle(void) {
#if defined(__x86_64__)
  asm volatile("hlt");
#else
  spinlock_cpu_relax();
#endif
}

typedef struct kcondvar_wait_node {
  struct kcondvar_wait_node* next;
  proc_info_p                proc;
} kcondvar_wait_node_t;

static void kcondvar_enqueue(kcondvar_t* cv, kcondvar_wait_node_t* node) {
  node->next = NULL;
  if(cv->waiters_tail) {
    cv->waiters_tail->next = node;
  } else {
    cv->waiters_head = node;
  }
  cv->waiters_tail = node;
}

static kcondvar_wait_node_t* kcondvar_dequeue(kcondvar_t* cv) {
  kcondvar_wait_node_t* node = cv->waiters_head;
  if(node != NULL) {
    cv->waiters_head = node->next;
    if(cv->waiters_head == NULL) {
      cv->waiters_tail = NULL;
    }
  }
  return node;
}

void kcondvar_wait(kcondvar_t* cv, kmutex_t* mutex) {
  if(cv == NULL || mutex == NULL || current == NULL || mutex->owner != current) {
    if(current) {
      current->err_no = EINVAL;
    }
    return;
  }

  // The blocked call owns this node until it is dequeued or cancelled below.
  // Registering a wait must never need heap memory while holding the predicate.
  kcondvar_wait_node_t node = { .proc = current };

  // Do not let the scheduler park this task while it still owns the mutex.
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&cv->lock);
  if(current != NULL) {
    current->state = PROC_STATE_WAITING;
    kcondvar_enqueue(cv, &node);
  }
  spinlock_unlock(&cv->lock);

  kmutex_unlock(mutex);

  proc_request_yield();
  interrupts_restore(flags);
  enable_interrupts();
  while(current->state == PROC_STATE_WAITING) {
    kcondvar_wait_cycle();
  }
  // Unrelated scheduler wakeups are allowed to act as spurious CV wakeups.
  // Unlink before returning so the queue cannot retain a pointer to our stack.
  flags = interrupts_save_disable();
  spinlock_lock(&cv->lock);
  kcondvar_wait_node_t* prev = NULL;
  kcondvar_wait_node_t** link = &cv->waiters_head;
  while(*link != NULL) {
    if(*link == &node) {
      *link = node.next;
      if(cv->waiters_tail == &node) {
        cv->waiters_tail = prev;
      }
      break;
    }
    prev = *link;
    link = &(*link)->next;
  }
  spinlock_unlock(&cv->lock);
  interrupts_restore(flags);
  while(kmutex_lock(mutex) != 0) {
    proc_request_yield();
    enable_interrupts();
    while(current->state == PROC_STATE_WAITING) {
      kcondvar_wait_cycle();
    }
  }
}

static bool kcondvar_wake_one(kcondvar_t* cv) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&cv->lock);
  kcondvar_wait_node_t* node = kcondvar_dequeue(cv);
  // Do not touch the waiter's stack after making it runnable.
  proc_info_p proc = node != NULL ? node->proc : NULL;
  bool found = node != NULL;
  spinlock_unlock(&cv->lock);
  if(proc != NULL) {
    if(proc == current) {
      proc->state = PROC_STATE_RUNNING;
    } else {
      proc_mark_ready(proc);
    }
  }
  interrupts_restore(flags);
  return found;
}

void kcondvar_signal(kcondvar_t* cv) {
  if(cv != NULL) {
    kcondvar_wake_one(cv);
  }
}

void kcondvar_broadcast(kcondvar_t* cv) {
  if(cv == NULL) {
    return;
  }
  while(kcondvar_wake_one(cv)) {
  }
}
