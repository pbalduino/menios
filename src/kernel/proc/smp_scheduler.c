#include "runqueue.h"
#include <errno.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/context_switch.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/smp.h>
#include <kernel/smp_scheduler.h>
#include <kernel/tsc.h>
#include <string.h>

struct ap_scheduler {
  spinlock_t lock;             // Protects remote publication and stealing.
  uint64_t dispatcher_rsp;     // Remaining fields belong to the local CPU.
  proc_info_p sleepers;
  bool ticks;
};
static DEFINE_PERCPU(struct ap_scheduler, ap_scheduler);
static unsigned placement;

static bool online(size_t cpu) {
  struct smp_cpu* target = smp_cpu_at(cpu);
  return cpu && target && __atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == CPU_ONLINE;
}

static size_t choose_cpu(size_t affinity) {
  if(affinity != KTHREAD_CPU_ANY) { return online(affinity) ? affinity : 0; }
  size_t aps = smp_cpu_count() - 1;
  if(!aps) { return 0; }
  unsigned first = __atomic_fetch_add(&placement, 1, __ATOMIC_RELAXED);
  for(size_t i = 0; i < aps; ++i) {
    size_t cpu = 1 + (first + i) % aps;
    if(online(cpu)) { return cpu; }
  }
  return 0;
}

static proc_info_p take_task(size_t cpu, bool stealing) {
  scheduler_queue_t* queues = proc_cpu_queues(cpu);
  struct ap_scheduler* local = &per_cpu(ap_scheduler, cpu);
  spinlock_lock(&local->lock);
  proc_info_p task = NULL;
  for(int priority = PROC_PRIORITY_MAX; priority >= 0 && !task; --priority) {
    scheduler_queue_t* q = &queues[priority];
    proc_info_p prev = NULL;
    for(proc_info_p p = q->head; p; p = p->next) {
      kthread_t* thread = p->arguments;
      if(!stealing || thread->affinity == KTHREAD_CPU_ANY) {
        task = queue_take(q, prev, p);
        break;
      }
      prev = p;
    }
  }
  spinlock_unlock(&local->lock);
  return task;
}

static void make_ready(size_t cpu, proc_info_p task) {
  struct ap_scheduler* target = &per_cpu(ap_scheduler, cpu);
  spinlock_lock(&target->lock);
  task->state = PROC_STATE_READY;
  queue_append(&proc_cpu_queues(cpu)[task->priority], task);
  spinlock_unlock(&target->lock);
}

static void set_ticks(struct ap_scheduler* local, bool on) {
  if(on == local->ticks) { return; }
  if(on) { lapic_start_ap_ticks(); }
  else { write_lapic(LAPIC_TIMER_LVT, 1u << 16); }
  local->ticks = on;
}

bool smp_schedule_one(void) {
  size_t cpu = smp_current_index();
  struct ap_scheduler* local = &this_cpu(ap_scheduler);
  uint64_t now = read_tsc();
  proc_info_p* link = &local->sleepers;
  while(*link) {
    proc_info_p p = *link;
    if(now < p->sleep_until) { link = &p->next; continue; }
    *link = p->next;
    make_ready(cpu, p);
  }
  proc_info_p task = take_task(cpu, false);
  for(size_t i = 1; !task && i < smp_cpu_count(); ++i) {
    if(i != cpu && online(i)) {
      task = take_task(i, true);
      if(task) { __atomic_add_fetch(&smp_cpu_at(cpu)->steals, 1, __ATOMIC_RELAXED); }
    }
  }
  set_ticks(local, task || local->sleepers);
  if(!task) { return false; }
  task->state = PROC_STATE_RUNNING;
  ++task->dispatch_count;
  __atomic_add_fetch(&smp_cpu_at(cpu)->dispatches, 1, __ATOMIC_RELAXED);
  current = task;
  uint64_t start = read_tsc();
  context_switch(&local->dispatcher_rsp, task->kernel_rsp);
  // Switching back to the dispatcher commits the saved stack pointer before
  // publishing the task to a thief or allowing a joiner to free its stack.
  current = NULL;
  task->exec_time += tsc_ticks_to_ns(read_tsc() - start) / 1000;
  if(task->state == PROC_STATE_SLEEPING) {
    task->next = local->sleepers;
    local->sleepers = task;
  } else if(task->state == PROC_STATE_TERMINATED) {
    kthread_t* thread = task->arguments;
    __atomic_store_n(&thread->finished, true, __ATOMIC_RELEASE);
  } else { make_ready(cpu, task); }
  return true;
}

bool smp_thread_active(void) {
  return smp_current_index() && current != NULL;
}

static void suspend_task(proc_state_t state) {
  proc_info_p task = current;
  task->state = state;
  context_switch(&task->kernel_rsp, this_cpu(ap_scheduler).dispatcher_rsp);
}

void smp_timer_tick(void) {
  apic_send_eoi();
  if(current) { suspend_task(PROC_STATE_READY); }
}

void kthread_yield(void) {
  uint64_t flags = interrupts_save_disable();
  if(smp_thread_active()) { suspend_task(PROC_STATE_READY); }
  else { proc_request_yield(); }
  interrupts_restore(flags);
}

void smp_thread_sleep(uint64_t ms) {
  uint64_t flags = interrupts_save_disable();
  uint64_t now = read_tsc();
  uint64_t hz = tsc_frequency_hz();
  uint64_t ticks_per_ms = hz / 1000 + (hz % 1000 != 0);
  if(!ticks_per_ms) { ticks_per_ms = 1; }
  current->sleep_until = ms > (UINT64_MAX - now) / ticks_per_ms ? UINT64_MAX : now + ms * ticks_per_ms;
  suspend_task(PROC_STATE_SLEEPING);
  interrupts_restore(flags);
}

void smp_thread_exit(int code) {
  ktls_cleanup(current);
  disable_interrupts();
  kthread_t* thread = current->arguments;
  thread->exit_code = code;
  suspend_task(PROC_STATE_TERMINATED);
  __builtin_trap();
}

static void first_entry(void) {
  kthread_t* thread = current->arguments;
  enable_interrupts();
  smp_thread_exit(thread->entrypoint(thread->arguments));
}

int kthread_create_on(kthread_t* thread, size_t affinity, unsigned priority, const char* name,
                      int (*entry)(void*), void* argument) {
  if(!thread || !entry || !name || priority > PROC_PRIORITY_MAX) { return -EINVAL; }
  if(thread->proc) { return -EBUSY; }
  size_t cpu = choose_cpu(affinity);
  if(!cpu) { return -ENODEV; }
  proc_info_p task = kcalloc(1, sizeof(*task));
  if(!task) { return -ENOMEM; }
  task->stack_pointer = kmalloc(PROC_STACK_SIZE + 15);
  if(!task->stack_pointer) { kfree(task); return -ENOMEM; }
  task->stack_base = (void*)(((uintptr_t)task->stack_pointer + 15) & ~(uintptr_t)15);
  task->pid = task->tid = proc_allocate_id();
  task->address_space_root = pmm_get_kernel_cr3();
  task->priority = priority;
  task->arguments = thread;
  strncpy(task->name, name, sizeof(task->name) - 1);
  proc_prepare_kernel_frame(task, first_entry);
  *thread = (kthread_t){.name=name, .entrypoint=entry, .arguments=argument,
                       .proc=task, .on_ap=true, .affinity=affinity};
  // Hold the destination queue lock through delivery and publication. Other
  // CPUs cannot steal this task before the caller has committed ownership.
  struct ap_scheduler* target = &per_cpu(ap_scheduler, cpu);
  uint64_t flags = spinlock_lock_irqsave(&target->lock);
  bool sent = smp_kick_cpu(cpu);
  if(sent) {
    task->state = PROC_STATE_READY;
    queue_append(&proc_cpu_queues(cpu)[priority], task);
  }
  spinlock_unlock_irqrestore(&target->lock, flags);
  if(!sent) {
    thread->proc = NULL;
    kfree(task->stack_pointer);
    kfree(task);
    return -EIO;
  }
  return 0;
}

int smp_thread_join(kthread_t* thread) {
  if(__atomic_exchange_n(&thread->joined, true, __ATOMIC_ACQ_REL)) { return -EINVAL; }
  if(current && thread->proc == current) {
    __atomic_store_n(&thread->joined, false, __ATOMIC_RELEASE);
    return -EDEADLK;
  }
  while(!__atomic_load_n(&thread->finished, __ATOMIC_ACQUIRE)) { ksleep(1); }
  proc_info_p task = thread->proc;
  int result = thread->exit_code;
  thread->proc = NULL;
  kfree(task->stack_pointer);
  kfree(task);
  return result;
}
