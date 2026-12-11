#ifndef MENIOS_RUNQUEUE_H
#define MENIOS_RUNQUEUE_H
#include <kernel/proc.h>

typedef struct scheduler_queue_t {
  proc_info_p head;
  proc_info_p tail;
} scheduler_queue_t;

static inline void queue_append(scheduler_queue_t* q, proc_info_p task) {
  task->next = NULL;
  if(q->tail) { q->tail->next = task; }
  else { q->head = task; }
  q->tail = task;
}
static inline proc_info_p queue_take(scheduler_queue_t* q, proc_info_p prev, proc_info_p node) {
  if(prev) { prev->next = node->next; }
  else { q->head = node->next; }
  if(q->tail == node) { q->tail = prev; }
  node->next = NULL;
  return node;
}

void proc_save_fp(proc_info_p task);
void proc_restore_fp(proc_info_p task);
void proc_finish_switch(void);
uint32_t proc_allocate_id(void);
scheduler_queue_t* proc_cpu_queues(size_t cpu);
void proc_prepare_kernel_frame(proc_info_p task, void (*entry)(void));
#endif
