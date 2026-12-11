#include "runqueue.h"
#include <errno.h>
#include <kernel/arch/x86_64/apic.h>
#include <kernel/context_switch.h>
#include <kernel/msr.h>
#include <kernel/arch/x86_64/gdt.h>
#include <kernel/syscall_entry.h>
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
  proc_info_p user;            // Reserved and released by the BSP.
  unsigned user_phase;
  uint64_t user_elapsed_us;
  bool ticks;
};
static DEFINE_PERCPU(struct ap_scheduler, ap_scheduler);
static unsigned placement;
// The dispatcher publishes saved stacks under this lock. Only the BSP
// traverses the list of donation participants and the return reservation.
static spinlock_t service_lock;
static scheduler_queue_t service_requests;
static bool service_pending;
static proc_info_p returning_kernel;
proc_info_p smp_mutex_tasks;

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
  queue_append(&proc_cpu_queues(cpu)[__atomic_load_n(&task->priority, __ATOMIC_ACQUIRE)], task);
  spinlock_unlock(&target->lock);
}

static void set_ticks(struct ap_scheduler* local, bool on) {
  if(on == local->ticks) { return; }
  if(on) { lapic_start_ap_ticks(); }
  else { write_lapic(LAPIC_TIMER_LVT, 1u << 16); }
  local->ticks = on;
}

// One user stack per destination can be in transit. The BSP owns all
// process metadata. Only the executing CPU touches the stack and FP image.
enum { USER_IDLE, USER_READY, USER_RETURNED };
static struct ap_scheduler* pending_user;
static unsigned remote_users;
static size_t user_placement;

bool smp_has_remote_users(void) {
  return __atomic_load_n(&remote_users, __ATOMIC_ACQUIRE) != 0;
}

// Called with IRQs masked at an actual return to ring 3, with user GS active.
void smp_user_offer(cpu_state_p frame) {
  if((frame->cs & 3) != 3 || !current->group_leader || !current->thread_context ||
     smp_cpu_count() < 2 || current->state != PROC_STATE_RUNNING) { return; }
  uint64_t now = unix_time_us();
  // Give syscall-heavy workers a local slice between remote dispatches.
  if(current->last_remote_us && now - current->last_remote_us < current->quantum_us) { return; }
  size_t peers = smp_cpu_count() - 1;
  for(size_t i = 0; i < peers; ++i) {
    size_t cpu = 1 + (user_placement + i) % peers;
    if(!online(cpu)) { continue; }
    struct ap_scheduler* dest = &per_cpu(ap_scheduler, cpu);
    if(dest->user) { continue; }
    user_placement = cpu;
    current->user_cpu = cpu;
    current->syscall_defer_signals = true;
    current->state = PROC_STATE_WAITING;
    dest->user = current;
    pending_user = dest;
    __atomic_add_fetch(&remote_users, 1, __ATOMIC_RELEASE);
    proc_request_yield();
    proc_switch(NULL);
    return;
  }
}

void smp_publish_stacks(void) {
  if(returning_kernel) {
    proc_info_p task = returning_kernel;
    returning_kernel = NULL;
    size_t cpu = task->mutex_cpu;
    make_ready(cpu, task);
    smp_kick_cpu(cpu);
  }
  // The old kernel stack can only be published by the incoming stack.
  struct ap_scheduler* dest = pending_user;
  if(dest) {
    pending_user = NULL;
    if(dest->user->stopped) {
      dest->user->user_cpu = 0;
      dest->user->syscall_defer_signals = false;
      dest->user = NULL;
      __atomic_sub_fetch(&remote_users, 1, __ATOMIC_RELEASE);
      return;
    }
    size_t cpu = dest->user->user_cpu;
    __atomic_store_n(&dest->user_phase, USER_READY, __ATOMIC_RELEASE);
    while(!smp_kick_cpu(cpu)) { spinlock_cpu_relax(); }
  }
}

void smp_user_collect(void) {
  if(!smp_has_remote_users()) { return; }
  for(size_t i = 1; i < smp_cpu_count(); ++i) {
    if(!online(i)) { continue; }
    struct ap_scheduler* slot = &per_cpu(ap_scheduler, i);
    if(__atomic_load_n(&slot->user_phase, __ATOMIC_ACQUIRE) != USER_RETURNED) { continue; }
    proc_info_p task = slot->user;
    task->exec_time += slot->user_elapsed_us;
    proc_group(task)->process_cpu_us += slot->user_elapsed_us;
    task->last_remote_us = unix_time_us();
    task->user_cpu = 0;
    slot->user = NULL;
    __atomic_store_n(&slot->user_phase, USER_IDLE, __ATOMIC_RELEASE);
    __atomic_sub_fetch(&remote_users, 1, __ATOMIC_RELEASE);
    proc_mark_ready(task);
  }
}

// The BSP invokes this with IRQs masked before snapshotting or stopping a
// process. A peer acknowledges only after leaving its stack and CR3.
void smp_user_quiesce(proc_info_p group) {
  if(!smp_has_remote_users()) { return; }
  for(size_t cpu = 1; cpu < smp_cpu_count(); ++cpu) {
    if(!online(cpu)) { continue; }
    struct ap_scheduler* slot = &per_cpu(ap_scheduler, cpu);
    if(slot == pending_user || !slot->user || proc_group(slot->user) != group) { continue; }
    smp_kick_cpu(cpu);
    while(__atomic_load_n(&slot->user_phase, __ATOMIC_ACQUIRE) != USER_RETURNED) {
      spinlock_cpu_relax();
    }
  }
  smp_user_collect();
}

static void dispatch_user(struct ap_scheduler* local, size_t cpu) {
  proc_info_p task = local->user;
  uintptr_t stack = proc_kernel_stack_top(task);
  current = task;
  set_ticks(local, true);
  tss_update_kernel_stack(stack);
  syscall_set_kernel_stack(stack);
  write_cr3(task->address_space_root);
  msr_write(IA32_FS_BASE, task->thread_context);
  proc_restore_fp(task);
  __atomic_add_fetch(&smp_cpu_at(cpu)->dispatches, 1, __ATOMIC_RELAXED);
  uint64_t start = read_tsc();
  context_switch(&local->dispatcher_rsp, task->kernel_rsp);
  local->user_elapsed_us = tsc_ticks_to_ns(read_tsc() - start) / 1000;
  proc_save_fp(task);
  msr_write(IA32_FS_BASE, 0);
  write_cr3(pmm_get_kernel_cr3());
  tss_update_kernel_stack(smp_cpu_at(cpu)->stack_top);
  syscall_set_kernel_stack(smp_cpu_at(cpu)->stack_top);
  current = NULL;
  __atomic_store_n(&local->user_phase, USER_RETURNED, __ATOMIC_RELEASE);
}

void smp_user_kernel_entry(bool swapped_gs) {
  if(!smp_current_index()) { return; }
  if(swapped_gs) { asm volatile("swapgs" ::: "memory"); }
  context_switch(&current->kernel_rsp, this_cpu(ap_scheduler).dispatcher_rsp);
  // The BSP now owns this task's stack, address space and pending signals.
  proc_finish_switch();
  current->syscall_defer_signals = false;
  if(swapped_gs) { asm volatile("swapgs" ::: "memory"); }
}

bool smp_schedule_one(void) {
  size_t cpu = smp_current_index();
  struct ap_scheduler* local = &this_cpu(ap_scheduler);
  if(__atomic_load_n(&local->user_phase, __ATOMIC_ACQUIRE) == USER_READY) {
    dispatch_user(local, cpu);
    return true;
  }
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
  if(task->state == PROC_STATE_BSP_SERVICE) {
    spinlock_lock(&service_lock);
    queue_append(&service_requests, task);
    __atomic_store_n(&service_pending, true, __ATOMIC_RELEASE);
    spinlock_unlock(&service_lock);
    smp_kick_cpu(0);
  } else if(task->state == PROC_STATE_SLEEPING) {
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

void smp_collect_mutex_requests(void) {
  if(!__atomic_load_n(&service_pending, __ATOMIC_ACQUIRE)) { return; }
  spinlock_lock(&service_lock);
  proc_info_p list = service_requests.head;
  service_requests = (scheduler_queue_t){0};
  __atomic_store_n(&service_pending, false, __ATOMIC_RELEASE);
  spinlock_unlock(&service_lock);
  while(list) {
    proc_info_p task = list;
    list = task->next;
    task->next = NULL;
    task->mutex_service = true;
    proc_info_p* link = &smp_mutex_tasks;
    while(*link && *link != task) { link = &(*link)->donation_next; }
    if(!*link) { *link = task; }
    proc_mark_ready(task);
  }
}

bool smp_enter_mutex_service(void) {
  size_t cpu = smp_current_index();
  if(!cpu) { return false; }
  current->mutex_cpu = cpu;
  suspend_task(PROC_STATE_BSP_SERVICE);
  proc_finish_switch();
  return true;
}

void smp_leave_mutex_service(void) {
  current->mutex_service = false;
  returning_kernel = current;
  current->state = PROC_STATE_WAITING;
  proc_request_yield();
  proc_switch(NULL);
}

void smp_requeue_priority(proc_info_p task, uint8_t priority) {
  __atomic_store_n(&task->priority, priority, __ATOMIC_RELEASE);
  for(size_t cpu = 1; cpu < smp_cpu_count(); ++cpu) {
    if(!online(cpu)) { continue; }
    struct ap_scheduler* ap = &per_cpu(ap_scheduler, cpu);
    scheduler_queue_t* queues = proc_cpu_queues(cpu);
    spinlock_lock(&ap->lock);
    for(unsigned p = 0; p < PROC_PRIORITY_COUNT; ++p) {
      if(p == priority) { continue; }
      proc_info_p prev = NULL;
      for(proc_info_p t = queues[p].head; t; t = t->next) {
        if(t == task) {
          queue_take(&queues[p], prev, t);
          queue_append(&queues[priority], t);
          break;
        }
        prev = t;
      }
    }
    spinlock_unlock(&ap->lock);
    smp_kick_cpu(cpu);
  }
}

void smp_timer_tick(cpu_state_p frame) {
  apic_send_eoi();
  if(current && current->user_mode) {
    smp_user_kernel_entry(false);
    proc_switch(frame);
  } else if(current) { suspend_task(PROC_STATE_READY); }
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
  if(current->mutex_cpu) {
    smp_enter_mutex_service();
    proc_info_p* link = &smp_mutex_tasks;
    while(*link != current) { link = &(*link)->donation_next; }
    *link = current->donation_next;
    current->donation_next = NULL;
    smp_leave_mutex_service();
  }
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
  proc_set_priority(task, priority);
  task->ap_kernel = true;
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
