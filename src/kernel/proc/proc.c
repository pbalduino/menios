#include <kernel/uaccess.h>
#include "runqueue.h"
#include <kernel/percpu.h>
#include <kernel/smp.h>
#include <kernel/smp_scheduler.h>
#include <kernel/console.h>
#include <kernel/futex.h>
#include <kernel/framebuffer.h>
#include <kernel/arch/x86_64/cpu.h>
#include <kernel/arch/x86_64/gdt.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/mman.h>
#include <kernel/msr.h>
#include <limits.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/context_switch.h>
#include <kernel/serial.h>
#include <kernel/syscall_entry.h>
#include <kernel/thread.h>
#include <kernel/tsc.h>
#include <kernel/timer.h>
#include <kernel/shm.h>
#include <menios/elf64.h>
#include <kernel/user/elf_loader.h>
#include <kernel/syscall.h>
#include <kernel/signal.h>
#include <kernel/vm.h>
#include <sys/wait.h>
#include <errno.h>
#include <kernel/arch/x86_64/apic.h>
#include <stdio.h>
#include <string.h>
#include <types.h>

#ifndef CONFIG_DEBUG_SCHEDULER
#define CONFIG_DEBUG_SCHEDULER 0
#endif

#if CONFIG_DEBUG_SCHEDULER
#define SCHED_TRACE(...) serial_printf(__VA_ARGS__)
#else
#define SCHED_TRACE(...) ((void)0)
#endif

static uint64_t next_task_id = PROC_INIT_PID + 1;
uint32_t proc_allocate_id(void) { return __atomic_fetch_add(&next_task_id, 1, __ATOMIC_RELAXED); }
static uint64_t last_exec = 0;

static void __attribute__((noreturn)) proc_first_entry(void);
static void proc_prepare_switch_frame(proc_info_p proc);
static void scheduler_reap_deferred(void);

extern void proc_enter_userspace(syscall_frame_t* frame) __attribute__((noreturn));

proc_info_t kernel_process_info = {
  .first_child = NULL,
  .sibling_next = NULL,
  .children_count = 0,
  .name = "kernel",
  .parent = NULL,
  .priority = PROC_PRIO_IDLE,
  .stack_base = NULL,
  .state = PROC_STATE_READY,
  .cwd = "/",
  .cwd_len = 1,
  .stop_status = 0,
  .continue_status = 0,
  .stopped = false,
  .stop_status_pending = false,
  .continued_pending = false
};

proc_info_p procs[PROC_MAX] = {
  &kernel_process_info
};

#if !defined(MENIOS_KERNEL) || defined(MENIOS_HOST_TEST)
proc_info_p current = &kernel_process_info;
#endif

proc_info_p proc_find_by_pid(uint32_t pid) {
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p proc = procs[i];
    if(proc != NULL && !proc->group_leader && proc->pid == pid) {
      return proc;
    }
  }
  return NULL;
}

typedef scheduler_queue_t priority_queues_t[PROC_PRIORITY_COUNT];
#ifdef MENIOS_KERNEL
static DEFINE_PERCPU(priority_queues_t, bootstrap_queues);
scheduler_queue_t* proc_cpu_queues(size_t cpu) { return per_cpu(bootstrap_queues, cpu); }
#else
static priority_queues_t bootstrap_queues;
#endif
static scheduler_queue_t* ready_queues = bootstrap_queues;
static proc_info_p sleep_queue_head = NULL;
static proc_info_p retired_processes = NULL;
static uint32_t scheduler_actions = 0;

static bool proc_table_insert(proc_info_p proc) {
  for(size_t i = 0; i < PROC_MAX; ++i) {
    if(procs[i] == NULL) {
      procs[i] = proc;
      return true;
    }
  }
  return false;
}

static void proc_table_remove(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  for(size_t i = 0; i < PROC_MAX; ++i) {
    if(procs[i] == proc) {
      procs[i] = NULL;
      return;
    }
  }
}

#ifdef MENIOS_TIMER_SELFTEST
static uint64_t scheduling_irq_us;
struct timer_wait_trace timer_wait_trace;
#endif

unsigned proc_load_q16[3];
static uint64_t next_load_sample = 5000000000ull;

static void sample_load(void) {
  uint64_t now = ns_from_boot();
  if(now < next_load_sample) { return; }
  unsigned runnable = 0;
  for(size_t i = 1; i < PROC_MAX; ++i) {
    proc_info_p p = procs[i];
    if(p && (p->state == PROC_STATE_READY || p->state == PROC_STATE_RUNNING ||
             p->state == PROC_STATE_BSP_SERVICE)) { ++runnable; }
  }
  // Five-second exponential decay for one, five and fifteen minutes, in Q16.
  static const unsigned decay[] = {60296,64453,65173};
  for(unsigned i=0;i<3;++i) {
    proc_load_q16[i] = ((uint64_t)proc_load_q16[i]*decay[i]+32768)/65536 +
                       runnable*(65536-decay[i]);
  }
  next_load_sample = now + 5000000000ull;
}

static void scheduler_timer_callback(void* arg) {
  sample_load();
#ifdef MENIOS_TIMER_SELFTEST
  scheduling_irq_us = timer_irq_entry_us;
#endif
  (void)proc_switch((cpu_state_p)arg);
}

void proc_prepare_kernel_frame(proc_info_p proc, void (*entry)(void)) {
  if(proc == NULL || proc->stack_base == NULL) {
    if(proc != NULL) {
      proc->cpu_state = NULL;
      proc->kernel_rsp = 0;
    }
    return;
  }

  uint8_t* top = (uint8_t*)proc->stack_base + PROC_STACK_SIZE;
  top -= sizeof(syscall_frame_t);
  proc->cpu_state = (cpu_state_t*)top;
  memset(proc->cpu_state, 0, sizeof(cpu_state_t));

  // context_switch restores six callee-saved registers before returning.
  // Leave the first C entry with RSP == 8 mod 16, as required by SysV.
  top -= sizeof(uint64_t);
  *((uint64_t*)top) = 0;
  top -= sizeof(uint64_t);
  *((uint64_t*)top) = (uint64_t)entry;
  top -= 6 * sizeof(uint64_t);
  memset(top, 0, 6 * sizeof(uint64_t));
  proc->kernel_rsp = (uint64_t)top;
}

static void proc_prepare_switch_frame(proc_info_p proc) { proc_prepare_kernel_frame(proc, proc_first_entry); }

static void __attribute__((noreturn)) proc_first_entry(void) {
  // A newly started task does not return through proc_switch.
  proc_finish_switch();
  proc_info_p proc = current;
  if(proc == NULL) {
    halt();
  }

  enable_interrupts();

  if(proc->user_mode) {
    syscall_frame_t* frame = (syscall_frame_t*)proc->cpu_state;
    if(frame == NULL) {
      halt();
    }
    proc_enter_userspace(frame);
  }

  void (*entrypoint)(void*) = proc->entrypoint;
  void* arg = proc->arguments;
  if(entrypoint != NULL) {
    entrypoint(arg);
  }

  proc_exit(0);
  halt();
}

static inline int encode_stopped_status(int signo) {
  return ((signo & 0x7f) << 8) | 0x7f;
}

static void ready_queue_remove(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  for(int pr = PROC_PRIO_IDLE; pr <= PROC_PRIORITY_MAX; ++pr) {
    scheduler_queue_t* queue = &ready_queues[pr];
    proc_info_p prev = NULL;
    proc_info_p node = queue->head;
    while(node) {
      if(node == proc) {
        queue_take(queue, prev, node);
        return;
      }
      prev = node;
      node = node->next;
    }
  }
}

static void sleep_queue_remove(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  proc_info_p prev = NULL;
  proc_info_p node = sleep_queue_head;
  while(node) {
    if(node == proc) {
      if(prev) {
        prev->next = node->next;
      } else {
        sleep_queue_head = node->next;
      }
      node->next = NULL;
      return;
    }
    prev = node;
    node = node->next;
  }
}

static void proc_link_child(proc_info_p parent, proc_info_p child) {
  if(parent == NULL || child == NULL) {
    return;
  }
  child->parent = parent;
  child->sibling_next = parent->first_child;
  parent->first_child = child;
  parent->children_count++;
  SCHED_TRACE("proc: parent=%s(pid=%u) forked child pid=%u\n",
              parent->name,
              parent->pid,
              child->pid);
}

#define SCHED_ACTION_FORCE (1u << 0)
#define SCHED_ACTION_SLEEP (1u << 1)

static const uint64_t scheduler_default_quanta[PROC_PRIORITY_COUNT] = {
  1000, 4000, 6000, 8000, 12000
};

static uint64_t scheduler_quantum_table[PROC_PRIORITY_COUNT] = {
  1000, 4000, 6000, 8000, 12000
};

static void scheduler_sleep_enqueue(proc_info_p proc);
static void scheduler_cleanup_process(proc_info_p proc);

static inline uint64_t scheduler_now_us(void) {
  return unix_time_us();
}

static void proc_release_user_memory(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  vm_unmap_all(proc);
  proc->user_segment_count = 0;
}

static void proc_free_resources(proc_info_p proc) {
  if(proc == NULL || proc == &kernel_process_info) {
    return;
  }

  ktls_cleanup(proc);
  proc_table_remove(proc);

  if(!proc->group_leader) {
    proc_shm_detach_all(proc);

    if(fb_is_owner(proc->pid)) {
      fb_release_owner(proc->pid);
    }

    proc_release_user_memory(proc);
    proc_file_table_cleanup(proc);

    if(proc->address_space_root && proc->address_space_root != pmm_get_kernel_cr3()) {
      pmm_free_pages(proc->address_space_root, 1);
      proc->address_space_root = 0;
    }
  }

  proc->cpu_state = NULL;

  if(proc->stack_pointer) {
    kfree(proc->stack_pointer);
    proc->stack_pointer = NULL;
    proc->stack_base = NULL;
  }

  kfree(proc);
}

static void ready_queue_push(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  if(proc->priority > PROC_PRIORITY_MAX) {
    proc->priority = PROC_PRIO_NORMAL;
  }

  scheduler_queue_t* queue = &ready_queues[proc->priority];
  queue_append(queue, proc);
}

static proc_info_p ready_queue_pop_at_priority(uint8_t priority) {
  if(priority > PROC_PRIORITY_MAX) {
    return NULL;
  }

  scheduler_queue_t* queue = &ready_queues[priority];
  while(queue->head) {
    proc_info_p proc = queue_take(queue, NULL, queue->head);

    if(proc->state == PROC_STATE_ZOMBIE) {
      continue;
    }

    if(proc->state == PROC_STATE_TERMINATED) {
      scheduler_cleanup_process(proc);
      continue;
    }

    if(proc->state == PROC_STATE_SLEEPING) {
      scheduler_sleep_enqueue(proc);
      continue;
    }

    if(proc->state == PROC_STATE_STOPPED) {
      continue;
    }

    return proc;
  }

  return NULL;
}

static proc_info_p ready_queue_pop_highest(void) {
  for(int pr = PROC_PRIORITY_MAX; pr >= PROC_PRIO_IDLE; --pr) {
    proc_info_p proc = ready_queue_pop_at_priority((uint8_t)pr);
    if(proc != NULL) {
      return proc;
    }
  }
  return NULL;
}

static uint8_t ready_queue_highest_priority(void) {
  for(int pr = PROC_PRIORITY_MAX; pr >= PROC_PRIO_IDLE; --pr) {
    if(ready_queues[pr].head != NULL) {
      return (uint8_t)pr;
    }
  }
  return PROC_PRIO_IDLE;
}

static void scheduler_sleep_enqueue(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  if(sleep_queue_head == NULL || proc->sleep_until < sleep_queue_head->sleep_until) {
    proc->next = sleep_queue_head;
    sleep_queue_head = proc;
    uint64_t now = scheduler_now_us();
    lapic_timer_deadline_us(proc->sleep_until > now ? proc->sleep_until - now : 0);
    return;
  }

  proc_info_p node = sleep_queue_head;
  while(node->next && node->next->sleep_until <= proc->sleep_until) {
    node = node->next;
  }
  proc->next = node->next;
  node->next = proc;
}

bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t length, bool write);

static void scheduler_wake_sleepers(uint64_t now) {
  bool recalculate_priorities = false;
  while(sleep_queue_head && sleep_queue_head->sleep_until <= now) {
    proc_info_p proc = sleep_queue_head;
    sleep_queue_head = proc->next;
    proc->last_wake_us = now;
    proc->next = NULL;
    proc->state = PROC_STATE_READY;
    proc->time_slice_remaining_us = proc->quantum_us;
    if(proc->waiting_on_kmutex) {
      // Expiry withdraws the donation even if the owner is still executing.
      proc_info_p owner = proc->wait_owner;
      if(owner && owner->priority > owner->base_priority) { recalculate_priorities = true; }
      proc->wait_owner = NULL;
      proc->donate_priority = false;
      scheduler_actions |= SCHED_ACTION_FORCE;
    }
    ready_queue_push(proc);
#ifdef MENIOS_TIMER_SELFTEST
    if(proc == timer_wait_trace.task) {
      timer_wait_trace.irq = scheduling_irq_us;
      timer_wait_trace.ready = unix_time_us();
    }
#endif
  }
  if(recalculate_priorities) { proc_update_donations(); }
#ifdef MENIOS_TIMER_SELFTEST
  scheduling_irq_us = 0;
#endif
  if(sleep_queue_head) {
    // Donation updates and page-table IPIs can consume part of the interval.
    uint64_t arm_time = scheduler_now_us();
    uint64_t due = sleep_queue_head->sleep_until;
    lapic_timer_deadline_us(due > arm_time ? due - arm_time : 0);
  }
}

static void scheduler_check_itimers(uint64_t now) {
  for(size_t idx = 0; idx < PROC_MAX; idx++) {
    proc_info_p proc = procs[idx];
    if(proc == NULL || proc == &kernel_process_info) {
      continue;
    }

    proc_itimer_t* timer = &proc->timers[PROC_ITIMER_REAL];
    if(!timer->active) {
      continue;
    }

    if(timer->expires_us > now) {
      continue;
    }

    proc_signal_send(proc, SIGALRM);

    if(timer->interval_us == 0) {
      timer->active = false;
      continue;
    }

    uint64_t interval = timer->interval_us;
    uint64_t next_expiry = timer->expires_us;

    if(next_expiry <= now) {
      uint64_t delta = now - next_expiry;
      uint64_t steps = delta / interval + 1;
      if(steps > (UINT64_MAX / interval)) {
        timer->active = false;
        continue;
      }
      next_expiry += steps * interval;
    }

    if(next_expiry <= now) {
      if(UINT64_MAX - now < interval) {
        timer->active = false;
        continue;
      }
      next_expiry = now + interval;
    }

    timer->expires_us = next_expiry;
  }
}

static void scheduler_cleanup_process(proc_info_p proc) {
  if(proc == NULL || proc == &kernel_process_info) {
    return;
  }

  ready_queue_remove(proc);
  sleep_queue_remove(proc);
  proc_free_resources(proc);
}

static void scheduler_retire_process(proc_info_p proc) {
  if(proc == NULL || proc == &kernel_process_info) {
    return;
  }
  ready_queue_remove(proc);
  sleep_queue_remove(proc);
  ktls_cleanup(proc);
  proc_table_remove(proc);
  proc->next = retired_processes;
  retired_processes = proc;
}

static void scheduler_reap_deferred(void) {
  // Called with interrupts disabled, after changing both CR3 and the stack.
  while(retired_processes != NULL) {
    proc_info_p proc = retired_processes;
    retired_processes = proc->next;
    proc->next = NULL;
    scheduler_cleanup_process(proc);
  }
}

void proc_finish_switch(void) {
#ifdef MENIOS_KERNEL
  if(smp_current_index()) { return; }
  smp_publish_stacks();
#endif
  scheduler_reap_deferred();
}

void proc_debug(cpu_state_p state) {
  SCHED_TRACE("proc_debug: %p\n", state);
  SCHED_TRACE("            cs:  %lx ss:  %lx rfl: %lx\n", state->cs, state->ss, state->rflags);
  SCHED_TRACE("proc_debug: rbp: %lx rdi: %lx rip: %lx rsi: %lx\n", state->rbp, state->rdi, state->rip, state->rsi);
  SCHED_TRACE("proc_debug: rsp: %lx rax: %lx rbx: %lx rcx: %lx\n", state->rsp, state->rax, state->rbx, state->rcx);
  SCHED_TRACE("proc_debug: rdx: %lx r8:  %lx r9:  %lx r10: %lx\n", state->rdx, state->r8, state->r9, state->r10);
}

// Kernel C is built without floating point. Preserve user x87, MXCSR and XMM
// state around switches and take a snapshot for fork and pthread creation.
void proc_save_fp(proc_info_p task) {
#ifndef MENIOS_HOST_TEST
  if(task && task->user_mode) {
    uintptr_t ptr = ((uintptr_t)task->fp_storage + 15) & ~(uintptr_t)15;
    asm volatile("fxsave64 (%0)" : : "r"(ptr) : "memory");
    task->fp_saved = true;
  }
#else
  (void)task;
#endif
}

void proc_restore_fp(proc_info_p task) {
#ifndef MENIOS_HOST_TEST
  static const unsigned char initial[512] __attribute__((aligned(16))) = {
    [0] = 0x7f, [1] = 0x03, [24] = 0x80, [25] = 0x1f
  };
  if(task->user_mode) {
    uintptr_t ptr = task->fp_saved ? (((uintptr_t)task->fp_storage + 15) & ~(uintptr_t)15) :
                                    (uintptr_t)initial;
    asm volatile("fxrstor64 (%0)" : : "r"(ptr) : "memory");
  }
#else
  (void)task;
#endif
}

uint64_t proc_cpu_time_us(bool whole_process) {
  uint64_t flags = interrupts_save_disable();
  uint64_t now = scheduler_now_us();
  uint64_t live = last_exec && now > last_exec ? now - last_exec : 0;
  uint64_t saved = whole_process ? proc_group(current)->process_cpu_us : current->exec_time;
  interrupts_restore(flags);
  return saved + live;
}

cpu_state_p proc_switch(cpu_state_p frame) {
  if(current == NULL) {
    current = &kernel_process_info;
  }

  proc_info_p previous = current;
  uint64_t now = scheduler_now_us();

  if(last_exec == 0) {
    last_exec = now;
  }

  uint64_t diff = now - last_exec;
  last_exec = now;
  // Charge the outgoing slice even if its caller just marked itself blocked or finished.
  previous->exec_time += diff;
  proc_group(previous)->process_cpu_us += diff;

  if(previous != NULL) {
    if(previous->cpu_state != NULL) {
      SCHED_TRACE("proc_switch: save pid=%u prev_rax=%lx frame->rax=%lx\n",
                  previous->pid,
                  previous->cpu_state ? previous->cpu_state->rax : 0xffffffffffffffffull,
                  frame ? frame->rax : 0);
    }
    if(frame != NULL && (frame->cs & 3u) == 3u) {
      if(!previous->syscall_gs_active) { proc_deliver_cancel(previous, frame); }
      if(!previous->syscall_defer_signals) { proc_signal_handle_pending(previous, frame, true); }
    }
  }

  if(previous && previous->cpu_state) {
    // Kernel interrupt frames stay on their suspended kernel stacks. Copying
    // them here would overwrite the saved user/syscall return frame.
    if(frame != NULL && (frame->cs & 3u) == 3u && frame != previous->cpu_state) {
      uintptr_t frame_addr = (uintptr_t)frame;
      const uintptr_t kernel_floor = 0xffff800000000000ull;
      if(frame_addr < kernel_floor) {
        SCHED_TRACE("proc_switch: low frame addr pid=%u frame=%p current_state=%p\n",
                    previous->pid,
                    (void*)frame,
                    (void*)previous->cpu_state);
      }
      SCHED_TRACE("proc_switch: memcpy save pid=%u frame=%p dest=%p size=%zu\n",
                  previous->pid,
                  (void*)frame,
                  (void*)previous->cpu_state,
                  sizeof(cpu_state_t));
      SCHED_TRACE("proc_switch: frame values rip=%lx rsp=%lx rdi=%lx rsi=%lx rdx=%lx rcx=%lx\n",
                  ((cpu_state_t*)frame)->rip,
                  ((cpu_state_t*)frame)->rsp,
                  ((cpu_state_t*)frame)->rdi,
                  ((cpu_state_t*)frame)->rsi,
                  ((cpu_state_t*)frame)->rdx,
                  ((cpu_state_t*)frame)->rcx);
      memcpy(previous->cpu_state, frame, sizeof(cpu_state_t));
    }
  }

#ifdef MENIOS_KERNEL
  smp_collect_mutex_requests();
  smp_user_collect();
#endif
  scheduler_wake_sleepers(now);
  scheduler_check_itimers(now);

  bool forced = (scheduler_actions & SCHED_ACTION_FORCE) != 0;
  bool to_sleep = (scheduler_actions & SCHED_ACTION_SLEEP) != 0;
  scheduler_actions = 0;

  if(previous != NULL && previous->state == PROC_STATE_RUNNING) {
    if(diff < previous->time_slice_remaining_us) {
      previous->time_slice_remaining_us -= diff;
    } else {
      previous->time_slice_remaining_us = 0;
    }
  }

  if(previous != NULL && previous->state == PROC_STATE_TERMINATED) {
    forced = true;
  }

  if(!forced && previous != NULL && previous->state == PROC_STATE_RUNNING) {
    if(previous->time_slice_remaining_us > 0 && ready_queue_highest_priority() <= previous->priority) {
      previous->last_dispatch_us = now;
      return frame;
    }
  }

  if(previous != NULL &&
     previous->syscall_gs_active &&
     !previous->syscall_gs_needs_restore) {
    __asm__ volatile("swapgs" ::: "memory");
    previous->syscall_gs_needs_restore = true;
  }

  if(previous != NULL) {
    SCHED_TRACE("proc_switch: before context switch prev_pid=%u prev_kernel_rsp=%lx frame=%p\n",
                previous->pid,
                (unsigned long)previous->kernel_rsp,
                (void*)frame);
    if(to_sleep) {
      previous->state = PROC_STATE_SLEEPING;
      scheduler_sleep_enqueue(previous);
    } else if(previous->state == PROC_STATE_ZOMBIE) {
      // keep zombie around for waitpid
    } else if(previous->state == PROC_STATE_TERMINATED) {
      // Keep the stack and kernel_rsp slot alive until context_switch finishes.
      scheduler_retire_process(previous);
    } else if(previous->state == PROC_STATE_RUNNING) {
      if(previous != &kernel_process_info) {
        previous->state = PROC_STATE_READY;
        previous->time_slice_remaining_us = previous->quantum_us;
        ready_queue_push(previous);
      } else {
        previous->time_slice_remaining_us = previous->quantum_us;
      }
    }
  }

  proc_info_p next;
  while(true) {
    next = ready_queue_pop_highest();
    if(next == NULL) {
      next = &kernel_process_info;
    }

    current = next;

    if(next->cpu_state == NULL) {
      next->cpu_state = kmalloc(sizeof(cpu_state_t));
      if(next->cpu_state == NULL) {
        halt();
      }
      memset(next->cpu_state, 0, sizeof(cpu_state_t));
    }

    // A suspended socket wait must unwind its buffers and file references
    // before user handlers or termination can run. syscall_finalize delivers it.
    proc_signal_delivery_t delivery = next->syscall_defer_signals ? PROC_SIGNAL_DELIVERY_NONE :
      proc_signal_handle_pending(next, next->cpu_state, previous == next);

    if(delivery == PROC_SIGNAL_DELIVERY_STOPPED &&
       next != &kernel_process_info) {
      continue;
    }

    if(delivery == PROC_SIGNAL_DELIVERY_TERMINATED &&
       next != &kernel_process_info) {
      if(next->state == PROC_STATE_TERMINATED) {
        scheduler_cleanup_process(next);
      }
      continue;
    }

    if(next->state == PROC_STATE_ZOMBIE ||
       next->state == PROC_STATE_TERMINATED) {
      if(next != &kernel_process_info) {
        if(next->state == PROC_STATE_TERMINATED) {
          scheduler_cleanup_process(next);
        }
        continue;
      }
    }

    break;
  }

#ifdef MENIOS_TIMER_SELFTEST
  if(timer_wait_trace.task && timer_wait_trace.ready && !timer_wait_trace.selected) {
    if(next == timer_wait_trace.task) { timer_wait_trace.selected = unix_time_us(); }
    else { ++timer_wait_trace.other_dispatches; }
  }
#endif
  next->state = PROC_STATE_RUNNING;
  next->dispatch_count++;
#ifdef MENIOS_KERNEL
  __atomic_add_fetch(&smp_cpu_at(0)->dispatches, 1, __ATOMIC_RELAXED);
#endif
  next->time_slice_remaining_us = next->quantum_us;
  next->last_dispatch_us = now;

  if(next->syscall_gs_needs_restore) {
    __asm__ volatile("swapgs" ::: "memory");
    next->syscall_gs_needs_restore = false;
  }

  phys_addr_t desired_cr3 = next->address_space_root ? next->address_space_root : pmm_get_kernel_cr3();
  if(read_cr3() != desired_cr3) {
    write_cr3(desired_cr3);
  }

  SCHED_TRACE("proc_switch: restore pid=%u cpu_state->rax=%lx\n",
              next->pid,
              next->cpu_state->rax);
  SCHED_TRACE("proc_switch: resume frame=%p rip=%lx rsp=%lx rdi=%lx rsi=%lx rdx=%lx rcx=%lx\n",
              (void*)next->cpu_state,
              next->cpu_state->rip,
              next->cpu_state->rsp,
              next->cpu_state->rdi,
              next->cpu_state->rsi,
              next->cpu_state->rdx,
              next->cpu_state->rcx);

  uint64_t kernel_stack = proc_kernel_stack_top(next);
  if(kernel_stack != 0) {
    tss_update_kernel_stack(kernel_stack);
    syscall_set_kernel_stack(kernel_stack);
  }

  if(next == previous) {
    return frame;
  }

  cpu_state_p next_frame = next->cpu_state;
  uint64_t next_rsp = next->kernel_rsp;
  if(next_rsp == 0) {
    next_rsp = (uint64_t)next_frame;
  }
  uint64_t* prev_slot = previous ? &previous->kernel_rsp : &next_rsp;
  SCHED_TRACE("proc_switch: context_switch prev_slot=%p *prev_slot=%lx next_rsp=%lx\n",
              (void*)prev_slot,
              previous ? (unsigned long)*prev_slot : (unsigned long)next_rsp,
              (unsigned long)next_rsp);
  msr_write(IA32_FS_BASE, next->thread_context);
  proc_save_fp(previous);
  proc_restore_fp(next);
  context_switch(prev_slot, next_rsp);
#ifdef MENIOS_TIMER_SELFTEST
  if(current == timer_wait_trace.task && timer_wait_trace.selected && !timer_wait_trace.switched) {
    timer_wait_trace.switched = unix_time_us();
  }
#endif
  proc_finish_switch();
  // The original caller resumes here when its own stack is selected again.
  return frame;
}

static void proc_create_with_id(proc_info_p proc, uint32_t pid, const char* name,
                                void (*entrypoint)(void *), void* arg) {
  proc->regions = (vm_region_map_t){0};
  memset(proc->name, 0, sizeof(proc->name));
  strncpy(proc->name, name, sizeof(proc->name) - 1);
  proc->first_child = NULL;
  proc->sibling_next = NULL;
  proc->children_count = 0;
  proc->parent = current;
  proc->pid = pid;
  proc->tid = proc->pid;
  proc->group_leader = NULL;
  proc->thread_name_set = false;
  proc->user_page_faults = 0;
  proc->syscall_count = proc->wait_count = proc->wait_ns = proc->deadlock_count = 0;
  proc->waiting_address = proc->wait_started_ns = proc->last_deadlock_owner = 0;
  memset(proc->lock_samples, 0, sizeof(proc->lock_samples));
  proc->ktls = (struct ktls_storage){0};
  proc->ap_kernel = false;
  proc->mutex_interruptible = false;
  proc->owned_futexes = NULL;
  proc->futex_wait = NULL;
  proc->wait_owner = NULL;
  proc->donate_priority = false;
  if(!proc_table_insert(proc)) { halt(); }
  proc_file_table_initialize(proc);
  if(current != NULL) {
    proc_file_table_clone(proc, current);
  }
  proc_signal_state_initialize(proc);
  proc->stopped = false;
  proc->stop_status_pending = false;
  proc->stop_status = 0;

  SCHED_TRACE("proc_create: Creating process %s - %s with arg %lx\n", name, proc->name, arg);

  // ensure the stack is aligned to a 16-byte boundary
  proc->stack_pointer = kmalloc(PROC_STACK_SIZE + 0xF);
  if(proc->stack_pointer == NULL) {
    serial_printf("proc_create: Failed to allocate stack for process %s\n", name);
    halt();
  }
  uintptr_t aligned = ((uintptr_t)proc->stack_pointer + 0xF) & ~((uintptr_t)0xF);
  proc->stack_base = (uintptr_t*)aligned;
  memset(proc->stack_base, 0, PROC_STACK_SIZE);
  SCHED_TRACE("proc_create: entrypoint @ %p, args @ %p\n", entrypoint, arg);
  proc->state = PROC_STATE_NEW;
  proc->entrypoint = entrypoint;
  proc->arguments = arg;
  proc->user_mode = false;
  proc->user_cpu = 0;
  proc->last_remote_us = 0;
  proc->user_stack_base_vaddr = 0;
  proc->user_stack_size = 0;
  proc->mmap_base = 0;
  proc->mmap_next = 0;
  proc->mmap_limit = 0;
  if(current != NULL && current->cwd_len > 0) {
    size_t copy_len = current->cwd_len < PROC_CWD_MAX - 1 ? current->cwd_len : PROC_CWD_MAX - 1;
    memcpy(proc->cwd, current->cwd, copy_len);
    proc->cwd[copy_len] = '\0';
    proc->cwd_len = copy_len;
  } else {
    proc->cwd[0] = '/';
    proc->cwd[1] = '\0';
    proc->cwd_len = 1;
  }
  proc->dispatch_count = 0;
  proc->exec_time = 0;
  proc->process_cpu_us = 0;
  proc->last_dispatch_us = 0;
  proc->waitpid_target = -1;
  proc->waitpid_waiting = false;
  proc->syscall_gs_active = false;
  proc->syscall_gs_needs_restore = false;
  proc_prepare_switch_frame(proc);
  proc->cpu_state->rip = (uint64_t)entrypoint;
  proc->cpu_state->rdi = (uint64_t)arg;
  proc->cpu_state->rsp = (uint64_t)proc->stack_base + PROC_STACK_SIZE;
  proc->cpu_state->rbp = proc->cpu_state->rsp;
  proc->cpu_state->rflags = 0x246;
  uint16_t cs = KERNEL_CODE_SEGMENT;
  uint16_t ss = KERNEL_DATA_SEGMENT;
  if(current != NULL && current->cpu_state != NULL) {
    cs = current->cpu_state->cs;
    ss = current->cpu_state->ss;
  }
  proc->cpu_state->cs = cs;
  proc->cpu_state->ss = ss;
  proc->address_space_root = pmm_get_kernel_cr3();
  proc->user_segment_count = 0;
  proc->shm_attachment_count = 0;
  proc_set_priority(proc, PROC_PRIO_NORMAL);
  proc->time_slice_remaining_us = proc->quantum_us;
}

void proc_create(proc_info_p proc, const char* name, void (*entrypoint)(void *), void* arg) {
  proc_create_with_id(proc, proc_allocate_id(), name, entrypoint, arg);
}

static inline bool segment_can_extend(const proc_user_segment_t* segment,
                                      phys_addr_t phys) {
  if(segment == NULL) {
    return false;
  }

  phys_addr_t expected = segment->phys + (phys_addr_t)segment->pages * PAGE_SIZE;
  return expected == phys;
}

static bool proc_register_user_segment_internal(proc_info_p proc, phys_addr_t phys, size_t pages) {
  if(pages == 0 || phys == 0) {
    return false;
  }

  if(proc->user_segment_count > 0) {
    proc_user_segment_t* last = &proc->user_segments[proc->user_segment_count - 1];
    if(segment_can_extend(last, phys)) {
      if(last->pages > SIZE_MAX - pages) {
        return false;
      }
      last->pages += pages;
      return true;
    }
  }

  if(proc->user_segment_count >= PROC_MAX_USER_SEGMENTS) {
    return false;
  }

  proc_user_segment_t* slot = &proc->user_segments[proc->user_segment_count++];
  slot->phys = phys;
  slot->pages = pages;
  return true;
}

bool proc_register_user_segment(proc_info_p proc, phys_addr_t phys, size_t pages) {
  return proc_register_user_segment_internal(proc, phys, pages);
}

static void proc_collapse_segment(proc_info_p proc, size_t index) {
  if(proc == NULL || index >= proc->user_segment_count) {
    return;
  }

  for(size_t j = index + 1; j < proc->user_segment_count; ++j) {
    proc->user_segments[j - 1] = proc->user_segments[j];
  }
  proc->user_segment_count--;
}

void proc_unregister_user_segment(proc_info_p proc, phys_addr_t phys, size_t pages) {
  if(proc == NULL || pages == 0) {
    return;
  }

  const phys_addr_t bytes = (phys_addr_t)pages * PAGE_SIZE;
  const phys_addr_t remove_start = phys;
  const phys_addr_t remove_end = remove_start + bytes;

  for(size_t i = 0; i < proc->user_segment_count; ++i) {
    proc_user_segment_t* segment = &proc->user_segments[i];
    const phys_addr_t seg_start = segment->phys;
    const phys_addr_t seg_end = seg_start + (phys_addr_t)segment->pages * PAGE_SIZE;

    if(remove_start < seg_start || remove_end > seg_end) {
      continue;
    }

    if(remove_start == seg_start && remove_end == seg_end) {
      proc_collapse_segment(proc, i);
      return;
    }

    if(remove_start == seg_start) {
      segment->phys = remove_end;
      segment->pages -= pages;
      return;
    }

    if(remove_end == seg_end) {
      segment->pages -= pages;
      return;
    }

    const phys_addr_t prefix_bytes = remove_start - seg_start;
    const size_t prefix_pages = (size_t)(prefix_bytes / PAGE_SIZE);
    const size_t suffix_pages = segment->pages - prefix_pages - pages;

    segment->pages = prefix_pages;

    if(suffix_pages == 0) {
      return;
    }

    if(proc->user_segment_count >= PROC_MAX_USER_SEGMENTS) {
      // Cannot record the suffix separately; leak prevention takes precedence.
      return;
    }

    for(size_t j = proc->user_segment_count; j > i + 1; --j) {
      proc->user_segments[j] = proc->user_segments[j - 1];
    }

    proc_user_segment_t* tail = &proc->user_segments[i + 1];
    tail->phys = remove_end;
    tail->pages = suffix_pages;
    proc->user_segment_count++;
    return;
  }
}

bool proc_shm_track_attachment(proc_info_p proc,
                               shm_region_t* region,
                               virt_addr_t base,
                               size_t length,
                               int shmid,
                               int flags) {
  if(proc == NULL || region == NULL || length == 0) {
    return false;
  }

  if(proc->shm_attachment_count >= PROC_MAX_SHM_ATTACHMENTS) {
    return false;
  }

  proc_shm_attachment_t* slot = &proc->shm_attachments[proc->shm_attachment_count++];
  slot->region = region;
  slot->base = base;
  slot->length = length;
  slot->shmid = shmid;
  slot->flags = flags;
  shm_region_increment_attachments(region);
  return true;
}

bool proc_shm_detach(proc_info_p proc, virt_addr_t base) {
  if(proc == NULL) {
    return false;
  }

  size_t index = 0;
  bool found = false;
  proc_shm_attachment_t attachment;

  for(; index < proc->shm_attachment_count; ++index) {
    if(proc->shm_attachments[index].base == base) {
      attachment = proc->shm_attachments[index];
      found = true;
      break;
    }
  }

  if(!found) {
    return false;
  }

  if(!vm_unmap(proc, attachment.base, attachment.length)) {
    return false;
  }

  for(size_t j = index + 1; j < proc->shm_attachment_count; ++j) {
    proc->shm_attachments[j - 1] = proc->shm_attachments[j];
  }
  proc->shm_attachment_count--;

  shm_region_decrement_attachments(attachment.region);
  shm_region_unref(attachment.region);
  return true;
}

bool proc_shm_remove_attachment(proc_info_p proc,
                                virt_addr_t base,
                                proc_shm_attachment_t* out) {
  if(proc == NULL) {
    return false;
  }

  for(size_t i = 0; i < proc->shm_attachment_count; ++i) {
    if(proc->shm_attachments[i].base == base) {
      if(out) {
        *out = proc->shm_attachments[i];
      }
      for(size_t j = i + 1; j < proc->shm_attachment_count; ++j) {
        proc->shm_attachments[j - 1] = proc->shm_attachments[j];
      }
      proc->shm_attachment_count--;
      return true;
    }
  }
  return false;
}

void proc_shm_detach_all(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  while(proc->shm_attachment_count > 0) {
    proc_shm_attachment_t attachment =
      proc->shm_attachments[proc->shm_attachment_count - 1];
    if(!proc_shm_detach(proc, attachment.base)) {
      break;
    }
  }
}

bool proc_shm_inherit(proc_info_p child, proc_info_p parent) {
  if(child == NULL || parent == NULL) {
    return false;
  }

  size_t original_count = child->shm_attachment_count;

  for(size_t i = 0; i < parent->shm_attachment_count; ++i) {
    proc_shm_attachment_t* attachment = &parent->shm_attachments[i];
    uint32_t flags = VM_REGION_FLAG_USER | VM_REGION_FLAG_READ;
    bool writable = (attachment->flags & SHM_RDONLY) == 0;
    if(writable) {
      flags |= VM_REGION_FLAG_WRITE;
    }

    shm_region_t* region = attachment->region;
    shm_region_ref(region);

    if(!vm_map_shared(child, region, attachment->base, flags, writable)) {
      shm_region_unref(region);
      goto inherit_fail;
    }

    if(!proc_shm_track_attachment(child,
                                  region,
                                  attachment->base,
                                  attachment->length,
                                  attachment->shmid,
                                  attachment->flags)) {
      vm_unmap(child, attachment->base, attachment->length);
      shm_region_unref(region);
      goto inherit_fail;
    }

    virt_addr_t end = attachment->base + attachment->length;
    virt_addr_t next = (end + PAGE_SIZE - 1) & ~((virt_addr_t)PAGE_SIZE - 1);
    if(next > child->mmap_next) {
      child->mmap_next = next;
    }
  }

  return true;

inherit_fail:
  while(child->shm_attachment_count > original_count) {
    proc_shm_attachment_t rollback = child->shm_attachments[child->shm_attachment_count - 1];
    vm_unmap(child, rollback.base, rollback.length);
    child->shm_attachment_count--;
    shm_region_decrement_attachments(rollback.region);
    shm_region_unref(rollback.region);
  }
  return false;
}

void scheduler_set_quantum(uint8_t priority, uint64_t quantum_us) {
  if(priority > PROC_PRIORITY_MAX || quantum_us == 0) {
    return;
  }
  scheduler_quantum_table[priority] = quantum_us;
}

uint64_t scheduler_get_quantum(uint8_t priority) {
  if(priority > PROC_PRIORITY_MAX) {
    priority = PROC_PRIO_NORMAL;
  }

  uint64_t quantum = scheduler_quantum_table[priority];
  if(quantum == 0) {
    quantum = scheduler_default_quanta[priority];
  }
  return quantum;
}

void proc_set_priority(proc_info_p proc, uint8_t priority) {
  if(proc == NULL) {
    return;
  }

  if(priority > PROC_PRIORITY_MAX) {
    priority = PROC_PRIO_NORMAL;
  }

  proc->base_priority = priority;
  proc->priority = priority;
  proc->quantum_us = scheduler_get_quantum(priority);
  if(proc->quantum_us == 0) {
    proc->quantum_us = scheduler_default_quanta[PROC_PRIO_NORMAL];
  }
  proc->time_slice_remaining_us = proc->quantum_us;
}

// The BSP owns the donation graph, including AP tasks while they hold locks.
void proc_update_donations(void) {
  proc_info_p tasks = NULL;
#ifdef MENIOS_KERNEL
  tasks = smp_mutex_tasks;
#endif
  for(unsigned i = 0; i < PROC_MAX; ++i) {
    if(procs[i]) {
      procs[i]->donation_next = tasks;
      tasks = procs[i];
    }
  }
  for(proc_info_p t = tasks; t; t = t->donation_next) { t->computed_priority = t->base_priority; }
  bool changed;
  do {
    changed = false;
    for(proc_info_p t = tasks; t; t = t->donation_next) {
      proc_info_p owner = t->wait_owner;
      if(!t->donate_priority || !owner) { continue; }
      for(proc_info_p p = tasks; p; p = p->donation_next) {
        if(p == owner && p->computed_priority < t->computed_priority) {
          p->computed_priority = t->computed_priority;
          changed = true;
        }
      }
    }
  } while(changed);
  for(proc_info_p t = tasks; t; t = t->donation_next) {
    uint8_t priority = t->computed_priority;
    if(__atomic_load_n(&t->priority, __ATOMIC_ACQUIRE) == priority) { continue; }
#ifdef MENIOS_KERNEL
    if(t->ap_kernel && !t->mutex_service) {
      smp_requeue_priority(t, priority);
      continue;
    }
#endif
    if(t->state == PROC_STATE_READY) { ready_queue_remove(t); }
    t->priority = priority;
    t->quantum_us = scheduler_get_quantum(priority);
    if(t->state == PROC_STATE_READY) { ready_queue_push(t); }
  }
}

void proc_request_yield(void) {
  scheduler_actions |= SCHED_ACTION_FORCE;
  if(current) {
    current->time_slice_remaining_us = 0;
  }
}

void proc_request_sleep(uint64_t duration_us) {
  if(current == NULL) {
    return;
  }

  if(duration_us == 0) {
    scheduler_actions |= SCHED_ACTION_FORCE;
    return;
  }

  current->sleep_until = scheduler_now_us() + duration_us;
  current->time_slice_remaining_us = 0;
  scheduler_actions |= (SCHED_ACTION_SLEEP | SCHED_ACTION_FORCE);
  SCHED_TRACE("proc_request_sleep: pid=%u duration=%lu\n",
              current->pid,
              (unsigned long)duration_us);
  SCHED_TRACE("proc_request_sleep: caller=%lx\n",
              (unsigned long)__builtin_return_address(0));
}

void proc_park_until(uint64_t deadline_us) {
  // The caller disables interrupts across registration and publication of its wait.
  if(deadline_us) {
    current->sleep_until = deadline_us;
    current->state = PROC_STATE_SLEEPING;
    scheduler_sleep_enqueue(current);
  } else { current->state = PROC_STATE_WAITING; }
  proc_request_yield();
}

void proc_wait_parked(void) {
  // Called with IRQs masked, after all backend locks have been released.
  // Switch off the parked stack immediately. Only the actual deadline needs
  // a timer interrupt, even when a virtual LAPIC has a large delivery delay.
  while(current->state == PROC_STATE_WAITING || current->state == PROC_STATE_SLEEPING) {
#ifdef MENIOS_HOST_TEST
    interrupts_restore(1ull << 9);
    (void)interrupts_save_disable();
#else
    proc_switch(NULL);
#endif
  }
}

void proc_request_block(void) {
  if(current == NULL) {
    return;
  }

  current->sleep_until = UINT64_MAX;
  current->time_slice_remaining_us = 0;
  scheduler_actions |= (SCHED_ACTION_SLEEP | SCHED_ACTION_FORCE);
}

void proc_mark_ready(proc_info_p proc) {
  if(proc && (proc->thread_finished || proc->stopped || proc->user_cpu)) { return; }
  if(proc == NULL) {
    return;
  }

  uint64_t flags = interrupts_save_disable();
  if(proc->state == PROC_STATE_TERMINATED || proc->state == PROC_STATE_READY) {
    interrupts_restore(flags);
    return;
  }

  sleep_queue_remove(proc);
  if(proc->mutex_interruptible && proc->donate_priority && proc_signal_has_unblocked(proc)) {
    proc->wait_owner = NULL;
    proc->donate_priority = false;
    proc_update_donations();
  }
  proc->state = PROC_STATE_READY;
  proc->time_slice_remaining_us = proc->quantum_us;
  proc->sleep_until = 0;
  ready_queue_push(proc);

  scheduler_actions |= SCHED_ACTION_FORCE;

  interrupts_restore(flags);
}

static void proc_wake_waiting_parent(proc_info_p owner) {
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p p = procs[i];
    if(p && proc_group(p) == owner->parent && p->waitpid_waiting &&
       (p->waitpid_target == -1 || p->waitpid_target == (int)owner->pid)) {
      p->waitpid_waiting = false;
      p->waitpid_target = -1;
      proc_mark_ready(p);
    }
  }
}

void proc_mark_stopped(proc_info_p proc, int signo) {
  proc_info_p owner = proc_group(proc);
  if(!owner || owner == &kernel_process_info) { return; }
#ifdef MENIOS_KERNEL
  smp_user_quiesce(owner);
#endif
  owner->stop_status = encode_stopped_status(signo);
  owner->stop_status_pending = true;
  owner->continue_status = 0;
  owner->continued_pending = false;
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p t = procs[i];
    if(!t || proc_group(t) != owner || t->thread_finished) { continue; }
    if(t->state == PROC_STATE_SLEEPING) { sleep_queue_remove(t); }
    if(t->state == PROC_STATE_READY) { ready_queue_remove(t); }
    t->stopped = true;
    t->state = PROC_STATE_STOPPED;
    t->time_slice_remaining_us = 0;
  }
  stdin_release_owner(owner->pid);
  proc_wake_waiting_parent(owner);
  scheduler_actions |= SCHED_ACTION_FORCE;
}

void proc_mark_continued(proc_info_p proc) {
  proc_info_p owner = proc_group(proc);
  if(!owner || owner == &kernel_process_info) { return; }
  owner->stop_status_pending = false;
  owner->continue_status = 0xffff;
  owner->continued_pending = true;
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p t = procs[i];
    if(t && proc_group(t) == owner && t->state == PROC_STATE_STOPPED) {
      t->stopped = false;
      proc_mark_ready(t);
    }
  }
  proc_wake_waiting_parent(owner);
}

proc_info_p proc_fork(proc_info_p parent, const syscall_frame_t* frame, int* err_out) {
  if(err_out) {
    *err_out = -ENOMEM;
  }

  if(parent == NULL || frame == NULL) {
    return NULL;
  }

  SCHED_TRACE("proc_fork: parent pid=%u entering\n", parent->pid);
  proc_info_p child = kmalloc(sizeof(proc_info_t));
  if(child == NULL) {
    serial_printf("proc_fork: kmalloc proc_info failed\n");
    return NULL;
  }
  memset(child, 0, sizeof(proc_info_t));
  proc_file_table_initialize(child);
  proc_file_table_clone(child, parent);
  proc_info_p caller = parent;
  parent = proc_group(parent);
  if(parent->cwd_len > 0 && parent->cwd[0] != '\0') {
    size_t copy_len = parent->cwd_len;
    if(copy_len >= PROC_CWD_MAX) {
      copy_len = PROC_CWD_MAX - 1;
    }
    memcpy(child->cwd, parent->cwd, copy_len);
    child->cwd[copy_len] = '\0';
    child->cwd_len = copy_len;
  } else {
    child->cwd[0] = '/';
    child->cwd[1] = '\0';
    child->cwd_len = 1;
  }
  proc_signal_state_copy(child, parent);
  child->signal_blocked = caller->signal_blocked;
  child->thread_name_set = caller->thread_name_set;
  memcpy(child->thread_name, caller->thread_name, sizeof(child->thread_name));
  child->thread_context = caller->thread_context;
  child->cancel_handler = caller->cancel_handler;
  child->cancel_async = caller->cancel_async;
  child->cancel_disabled = caller->cancel_disabled;
  memcpy(child->timers, parent->timers, sizeof(parent->timers));
  SCHED_TRACE("proc_fork: proc_info allocated\n");

  child->parent = parent;
  child->pid = proc_allocate_id();
  child->tid = child->pid;
  if(!proc_table_insert(child)) {
    proc_file_table_cleanup(child);
    kfree(child);
    if(err_out) { *err_out = -EAGAIN; }
    return NULL;
  }
  strncpy(child->name, parent->name, sizeof(child->name) - 1);
  child->name[sizeof(child->name) - 1] = '\0';
  child->user_mode = parent->user_mode;
  proc_save_fp(child);
  child->user_stack_base_vaddr = caller->user_stack_base_vaddr;
  child->user_stack_size = caller->user_stack_size;
  child->brk = parent->brk;
  child->heap = parent->heap;
  child->mmap_base = parent->mmap_base;
  child->mmap_next = parent->mmap_next;
  child->mmap_limit = parent->mmap_limit;
  child->err_no = 0;
  child->exit_code = 0;
  child->sleep_until = 0;
  child->exit_pending = false;
  child->syscall_defer_signals = false;
  child->last_dispatch_us = 0;
  child->dispatch_count = 0;
  child->exec_time = 0;
  child->waitpid_target = -1;
  child->waitpid_waiting = false;

  child->stack_pointer = kmalloc(PROC_STACK_SIZE + 0xF);
  if(child->stack_pointer == NULL) {
    serial_printf("proc_fork: stack allocation failed\n");
    proc_free_resources(child);
    return NULL;
  }
  uintptr_t aligned = ((uintptr_t)child->stack_pointer + 0xF) & ~((uintptr_t)0xF);
  child->stack_base = (uintptr_t*)aligned;
  memset(child->stack_base, 0, PROC_STACK_SIZE);
  SCHED_TRACE("proc_fork: stack allocated aligned=%p\n", child->stack_base);

  proc_prepare_switch_frame(child);
  SCHED_TRACE("proc_fork: cpu_state allocated\n");

  phys_addr_t new_root = pmm_clone_kernel_address_space();
  if(new_root == 0) {
    serial_printf("proc_fork: clone address space failed\n");
    proc_free_resources(child);
    return NULL;
  }
  child->address_space_root = new_root;
  SCHED_TRACE("proc_fork: new address space=%lx\n", (unsigned long)new_root);

  child->user_segment_count = 0;
  child->shm_attachment_count = 0;
  child->regions.limit = parent->regions.limit;

#ifdef MENIOS_KERNEL
  smp_user_quiesce(parent);
#endif
  if(!vm_clone(child, parent)) {
    serial_printf("proc_fork: vm_clone failed\n");
    proc_free_resources(child);
    return NULL;
  }
  SCHED_TRACE("proc_fork: vm_clone complete\n");

  if(!proc_shm_inherit(child, parent)) {
    serial_printf("proc_fork: shared memory inheritance failed\n");
    proc_free_resources(child);
    return NULL;
  }

  memcpy(child->cpu_state, frame, sizeof(syscall_frame_t));
  child->cpu_state->rax = 0;
  SCHED_TRACE("proc_fork: child pid=%u rax=%lu rip=%lx\n",
              child->pid,
              child->cpu_state->rax,
              child->cpu_state->rip);

  proc_set_priority(child, caller->base_priority);
  child->time_slice_remaining_us = child->quantum_us;
  child->state = PROC_STATE_READY;

  proc_link_child(parent, child);
  SCHED_TRACE("proc_fork: linked child pid=%u\n", child->pid);

  proc_execute(child);
  SCHED_TRACE("proc_fork: scheduled child pid=%u\n", child->pid);

  if(err_out) {
    *err_out = 0;
  }

  return child;
}

static bool proc_setup_exec_stack(proc_info_p proc,
                                 syscall_frame_t* frame,
                                 const proc_exec_args_t* args, const elf_startup_t* startup);

// Finish sibling syscalls on their own kernel stacks before replacing the VM.
static void proc_exec_stop_siblings(proc_info_p owner, proc_info_p caller, syscall_frame_t* frame) {
  owner->exec_requester = caller;
  for(;;) {
    bool waiting = false;
    for(size_t i = 0; i < PROC_MAX; i++) {
      proc_info_p t = procs[i];
      if(!t || t == caller || proc_group(t) != owner || t->thread_finished) { continue; }
      waiting = true;
      t->exit_for_exec = true;
      if(t->state == PROC_STATE_STOPPED) { t->stopped = false; }
      if(t->state == PROC_STATE_WAITING || t->state == PROC_STATE_SLEEPING || t->state == PROC_STATE_STOPPED) {
        proc_mark_ready(t);
      }
    }
    if(!waiting) { break; }
    caller->state = PROC_STATE_WAITING;
    proc_request_block();
    proc_switch((cpu_state_p)frame);
  }
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p t = procs[i];
    if(t && t != caller && t->group_leader == owner) { scheduler_retire_process(t); }
  }
  owner->exec_requester = NULL;
}

// The calling task keeps its active kernel stack. Move process ownership and
// family links to it if another task was the leader before exec.
static void proc_exec_promote(proc_info_p owner, proc_info_p caller) {
  if(owner == caller) { return; }
  caller->process_cpu_us = owner->process_cpu_us;
  caller->parent = owner->parent;
  caller->sibling_next = owner->sibling_next;
  caller->first_child = owner->first_child;
  caller->children_count = owner->children_count;
  if(caller->parent) {
    proc_info_p* link = &caller->parent->first_child;
    while(*link && *link != owner) { link = &(*link)->sibling_next; }
    if(*link) { *link = caller; }
  }
  for(proc_info_p c = caller->first_child; c; c = c->sibling_next) { c->parent = caller; }
  memcpy(caller->files, owner->files, sizeof(caller->files));
  memcpy(caller->signal_actions, owner->signal_actions, sizeof(caller->signal_actions));
  memcpy(caller->timers, owner->timers, sizeof(caller->timers));
  memcpy(caller->cwd, owner->cwd, sizeof(caller->cwd));
  caller->cwd_len = owner->cwd_len;
  caller->group_leader = NULL;
  caller->tid = caller->pid;
  owner->group_leader = caller;
  scheduler_retire_process(owner);
}

static bool proc_reserve_main_stack(proc_info_p proc) {
  proc->user_stack_base_vaddr = VM_STACK_TOP - VM_STACK_SIZE;
  proc->user_stack_size = VM_STACK_SIZE;
  return vm_region_add(proc, proc->user_stack_base_vaddr, VM_STACK_SIZE, VM_REGION_STACK,
                       VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE | VM_REGION_FLAG_USER |
                       VM_REGION_FLAG_GROW_DOWN | VM_REGION_FLAG_LAZY | VM_REGION_FLAG_GUARDED);
}

int proc_exec_image(proc_info_p proc,
                    const uint8_t* image,
                    size_t size,
                    syscall_frame_t* frame,
                    const proc_exec_args_t* args) {
  if(proc == NULL || image == NULL || size == 0 || frame == NULL) {
    return -EINVAL;
  }

  proc_info_p owner = proc_group(proc);
  if(owner->exec_requester || owner->group_exiting) { return -EBUSY; }
  SCHED_TRACE("proc_exec_image: pid=%u size=%lu\n", proc->pid, (unsigned long)size);

  uint8_t* elf_copy = kmalloc(size);
  if(elf_copy == NULL) {
    serial_printf("proc_exec_image: elf_copy allocation failed\n");
    return -ENOMEM;
  }

  memcpy(elf_copy, image, size);
  SCHED_TRACE("proc_exec_image: elf copied\n");

  phys_addr_t new_root = pmm_clone_kernel_address_space();
  if(new_root == 0) {
    kfree(elf_copy);
    serial_printf("proc_exec_image: clone address space failed\n");
    return -ENOMEM;
  }
  SCHED_TRACE("proc_exec_image: new_root=%lx\n", (unsigned long)new_root);

  proc_info_t* staging = kmalloc(sizeof(proc_info_t));
  if(staging == NULL) {
    pmm_free_pages(new_root, 1);
    kfree(elf_copy);
    serial_printf("proc_exec_image: staging allocation failed\n");
    return -ENOMEM;
  }

  memset(staging, 0, sizeof(*staging));
  staging->mmap_base = VM_MMAP_BASE;
  staging->mmap_limit = VM_MMAP_LIMIT;
  staging->regions.limit = owner->regions.limit;
  staging->pid = proc->pid;
  staging->address_space_root = new_root;

  virt_addr_t stack_top = VM_STACK_TOP;

  int result = -ENOMEM;

  if(!proc_reserve_main_stack(staging)) {
    serial_printf("proc_exec_image: vm_region_add stack failed\n");
    goto fail;
  }
  SCHED_TRACE("proc_exec_image: stack region added\n");

  vm_region_t* stack_region = vm_region_find(staging, staging->user_stack_base_vaddr);
  if(stack_region == NULL) {
    goto fail;
  }

  phys_addr_t stack_phys[PROC_INITIAL_STACK_PAGES];
  memset(stack_phys, 0, sizeof(stack_phys));
  size_t stack_pages_mapped = 0;

  for(size_t page = 0; page < PROC_INITIAL_STACK_PAGES; page++) {
    phys_addr_t phys = pmm_alloc_pages(1);
    if(phys == 0) {
      serial_printf("proc_exec_image: initial stack alloc failed (page=%zu)\n", page);
      goto fail_stack_map;
    }
    stack_phys[page] = phys;
    void* stack_page_ptr = (void*)physical_to_virtual(phys);
    memset(stack_page_ptr, 0, PAGE_SIZE);

    virt_addr_t page_addr = stack_top - (virt_addr_t)((page + 1u) * PAGE_SIZE);
    if(!pmm_map_page_in_root(new_root, page_addr, phys, true, true)) {
      serial_printf("proc_exec_image: map stack page failed (page=%zu)\n", page);
      pmm_free_pages(phys, 1);
      stack_phys[page] = 0;
      goto fail_stack_map;
    }
    stack_pages_mapped++;

    if(!pmm_set_page_executable(new_root, page_addr, false)) {
      serial_printf("proc_exec_image: stack execute protection failed (page=%zu)\n", page);
      goto fail_stack_map;
    }

    vm_region_note_mapping(stack_region, page_addr, PAGE_SIZE);
  }
  SCHED_TRACE("proc_exec_image: initial stack mapped (%zu pages)\n",
              stack_pages_mapped);

  elf_startup_t startup = {0};
  result = elf64_load_exec(staging, elf_copy, size, &startup);
  if(result) { goto fail; }
  uint64_t entry = startup.entry;
  syscall_frame_t prepared = {
    .rip = entry, .rsp = stack_top, .rbp = stack_top, .cs = USER_CODE_SEGMENT,
    .ss = USER_DATA_SEGMENT, .rflags = 0x202
  };
  if(!proc_setup_exec_stack(staging, &prepared, args, &startup)) { result = -EFAULT; goto fail; }
  if(!proc->cpu_state) {
    proc->cpu_state = kmalloc(sizeof(cpu_state_t));
    if(!proc->cpu_state) { result = -ENOMEM; goto fail; }
  }
  if(owner->exec_requester || owner->group_exiting) { result = -EBUSY; goto fail; }
  proc_exec_stop_siblings(owner, proc, frame);
  if(owner->group_exiting) { result = -EINTR; goto fail; }
  futex_release_owned(proc);
  proc_file_table_prepare_exec(owner);
  proc_shm_detach_all(owner);
  proc_release_user_memory(owner);
  if(current == proc) { write_cr3(new_root); }
  proc_exec_promote(owner, proc);
  proc->thread_detached = false;
  proc->thread_name_set = false;
  memset(proc->lock_samples, 0, sizeof(proc->lock_samples));
  proc->brk = 0;
  proc->heap = 0;

  phys_addr_t old_root = proc->address_space_root;

  if(old_root != 0 && old_root != new_root && old_root != pmm_get_kernel_cr3()) {
    pmm_free_pages(old_root, 1);
  }

  proc->address_space_root = new_root;
  proc->user_stack_base_vaddr = staging->user_stack_base_vaddr;
  proc->user_stack_size = staging->user_stack_size;
  proc->user_segment_count = staging->user_segment_count;
  memcpy(proc->user_segments,
         staging->user_segments,
         staging->user_segment_count * sizeof(proc_user_segment_t));
  proc->vm_fault_stats = staging->vm_fault_stats;
  rb_move(&proc->regions.tree, &staging->regions.tree);
  proc->regions.high_water = staging->regions.high_water;
  proc->regions.limit = staging->regions.limit;
  proc->shm_attachment_count = 0;
  proc->user_mode = true;
  proc->mmap_base = VM_MMAP_BASE;
  proc->mmap_next = proc->mmap_base;
  proc->mmap_limit = VM_MMAP_LIMIT;

  kfree(elf_copy);
  elf_copy = NULL;

  if(current == proc) {
    write_cr3(proc->address_space_root);
  }

  *frame = prepared;
  memcpy(proc->cpu_state, frame, sizeof(syscall_frame_t));
  SCHED_TRACE("proc_exec_image: completed successfully\n");

  if(args != NULL && args->argc > 0 && args->argv != NULL && args->argv[0] != NULL) {
    const char* path = args->argv[0];
    const char* base = strrchr(path, '/');
    const char* name = base ? base + 1 : path;
    if(name != NULL && name[0] != '\0') {
      memset(proc->name, 0, sizeof(proc->name));
      strncpy(proc->name, name, sizeof(proc->name) - 1);
      proc->name[sizeof(proc->name) - 1] = '\0';
    }
  }

  kfree(staging);

  // Handler and restorer addresses belong to the replaced executable.
  proc->fp_saved = false;
  proc_restore_fp(proc);
  proc->cancel_handler = 0;
  proc->cancel_async = proc->cancel_disabled = proc->cancel_pending = false;
  proc->thread_context = 0;
  msr_write(IA32_FS_BASE, 0);
  proc_signal_reset_on_exec(proc);
  return 0;

fail_stack_map:
  while(stack_pages_mapped > 0) {
    stack_pages_mapped--;
    phys_addr_t phys = stack_phys[stack_pages_mapped];
    if(phys != 0) {
      virt_addr_t page_addr = stack_top - (virt_addr_t)((stack_pages_mapped + 1u) * PAGE_SIZE);
      pmm_unmap_page_in_root(new_root, page_addr);
    }
  }
  goto fail;

fail:
  if(staging != NULL) {
    proc_release_user_memory(staging);
  }
  if(new_root != 0) {
    pmm_free_pages(new_root, 1);
  }
  if(elf_copy != NULL) {
    kfree(elf_copy);
  }
  if(staging != NULL) {
    kfree(staging);
  }
  serial_printf("proc_exec_image: failing with result=%d\n", result);
  return result;
}

static bool proc_push_args(proc_info_p image, char* const* strings, size_t count,
                           uintptr_t* sp, uintptr_t* vector) {
  if(count > (SIZE_MAX / sizeof(uintptr_t)) - 1) { return false; }
  size_t bytes = (count + 1) * sizeof(uintptr_t);
  uintptr_t* pointers = kmalloc(bytes);
  if(!pointers) { return false; }
  pointers[count] = 0;
  bool ok = true;
  for(size_t i = 0; i < count; i++) {
    pointers[i] = 0;
    if(!strings || !strings[i]) { continue; }
    size_t size = strlen(strings[i]) + 1;
    if(size > *sp - image->user_stack_base_vaddr) { ok = false; break; }
    *sp -= size;
    if(!proc_user_copy_out(image, *sp, strings[i], size)) { ok = false; break; }
    pointers[i] = *sp;
  }
  *sp &= ~(uintptr_t)15;
  if(ok && bytes <= *sp - image->user_stack_base_vaddr) {
    *sp -= bytes;
    *vector = *sp;
    ok = proc_user_copy_out(image, *sp, pointers, bytes);
  } else { ok = false; }
  kfree(pointers);
  return ok;
}

static bool proc_setup_exec_stack(proc_info_p image, syscall_frame_t* frame,
                                  const proc_exec_args_t* args, const elf_startup_t* startup) {
  proc_exec_args_t empty = {0};
  if(!args) { args = &empty; }
  uintptr_t sp = frame->rsp;
  uintptr_t envp, argv;
  if(!proc_push_args(image, args->envp, args->envc, &sp, &envp) ||
     !proc_push_args(image, args->argv, args->argc, &sp, &argv)) { return false; }
  if(startup->dynamic) {
    const uintptr_t aux[] = {
      AT_PHDR, startup->phdr, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, startup->phnum,
      AT_PAGESZ, PAGE_SIZE, AT_ENTRY, startup->main_entry, AT_BASE, startup->interp_bias,
      AT_MENIOS_BIAS, startup->main_bias, AT_SECURE, 0, AT_NULL, 0
    };
    // proc_push_args staged the strings and vectors above sp. Assemble the
    // contiguous AMD64 entry block below them in the unpublished address space.
    size_t words = 1 + args->argc + 1 + args->envc + 1;
    size_t bytes = words * sizeof(uintptr_t) + sizeof(aux);
    if(bytes > sp - image->user_stack_base_vaddr) { return false; }
    uintptr_t* block = kmalloc(bytes);
    if(!block) { return false; }
    block[0] = args->argc;
    bool ok = proc_user_copy_in(image, block + 1, argv, (args->argc + 1)*sizeof(uintptr_t)) &&
              proc_user_copy_in(image, block + args->argc + 2, envp, (args->envc + 1)*sizeof(uintptr_t));
    memcpy(block + words, aux, sizeof(aux));
    sp = (sp - bytes) & ~(uintptr_t)15;
    ok = ok && proc_user_copy_out(image, sp, block, bytes);
    kfree(block);
    if(!ok) { return false; }
    frame->rsp = sp;
    frame->rdi = args->argc;
    frame->rsi = sp + sizeof(uintptr_t);
    frame->rdx = sp + (args->argc + 2)*sizeof(uintptr_t);
    return true;
  }
  sp &= ~(uintptr_t)15;
  if(sp < image->user_stack_base_vaddr + sizeof(uintptr_t)) { return false; }
  sp -= sizeof(uintptr_t);
  if(!proc_user_write64(image, sp, args->argc)) { return false; }
  frame->rsp = sp;
  frame->rdi = args->argc;
  frame->rsi = argv;
  frame->rdx = envp;
  return true;
}

int proc_waitpid(proc_info_p caller, int pid, int options, int* status_out) {
  proc_info_p parent = proc_group(caller);
  if(parent == NULL) {
    return -EINVAL;
  }

  proc_info_p prev = NULL;
  proc_info_p child = parent->first_child;
  bool match_found = false;
  bool report_stopped = (options & WUNTRACED) != 0;
  bool report_continued = (options & WCONTINUED) != 0;

  if(child == NULL) {
    return -ECHILD;
  }

  while(child != NULL) {
    proc_info_p next = child->sibling_next;
    bool matches = (pid == -1) || (child->pid == (uint32_t)pid);
    if(matches) {
      match_found = true;

      if(child->stop_status_pending) {
        if(report_stopped) {
          if(status_out) {
            *status_out = child->stop_status;
          }
          child->stop_status_pending = false;
          caller->waitpid_waiting = false;
          caller->waitpid_target = -1;
          return (int)child->pid;
        }
      }

      if(child->continued_pending) {
        if(report_continued) {
          if(status_out) {
            *status_out = child->continue_status;
          }
          child->continued_pending = false;
          child->continue_status = 0;
          caller->waitpid_waiting = false;
          caller->waitpid_target = -1;
          return (int)child->pid;
        }
      }

      if(child->state == PROC_STATE_ZOMBIE) {
        int exit_code = child->exit_code;
        if(status_out) {
          *status_out = exit_code;
        }

        if(prev) {
          prev->sibling_next = child->sibling_next;
        } else {
          parent->first_child = child->sibling_next;
        }

        if(parent->children_count > 0) {
          parent->children_count--;
        }

        child->parent = NULL;
        child->sibling_next = NULL;
        child->state = PROC_STATE_TERMINATED;

        int reaped_pid = (int)child->pid;
        scheduler_cleanup_process(child);
        return reaped_pid;
      }

      if(pid > 0) {
        break;
      }
    }

    prev = child;
    child = next;
  }

  if(pid > 0 && !match_found) {
    return -ECHILD;
  }

  return 0;
}

bool proc_user_buffer_accessible(proc_info_p proc, const void* ptr, size_t length) {
  if(proc == NULL || ptr == NULL) {
    return false;
  }
  return proc_user_touch_range(proc, (virt_addr_t)ptr, length, false);
}

static bool proc_touch_range_locked(proc_info_p proc, virt_addr_t addr, size_t length, bool write) {
  proc = proc_group(proc);
  if(proc == NULL) {
    return false;
  }
  if(length == 0) {
    return true;
  }
  if(!uaccess_range(addr, length) || proc->address_space_root == 0) {
    return false;
  }
  size_t offset = 0;
  while(offset < length) {
    virt_addr_t address = addr + offset;
    vm_region_t* region = vm_region_find(proc, address);
    uint32_t access = write ? VM_REGION_FLAG_WRITE : VM_REGION_FLAG_READ;
    if(region == NULL || vm_region_is_guard(region, address) ||
       !(region->flags & VM_REGION_FLAG_USER) || !(vm_region_access(region, address) & access)) {
      return false;
    }
    bool writable = false, user = false;
    phys_addr_t frame;
    if(!pmm_get_mapping(proc->address_space_root, address, &frame, &writable, &user)) {
      if(!vm_region_handle_page_fault(proc, address, false, write, true) ||
         !pmm_get_mapping(proc->address_space_root, address, &frame, &writable, &user)) {
        return false;
      }
    }
    if(!user || (write && !writable)) {
      return false;
    }
    size_t chunk = PAGE_SIZE - (address & (PAGE_SIZE - 1));
    size_t region_remaining = region->length - (address - region->base);
    if(chunk > region_remaining) {
      chunk = region_remaining;
    }
    if(chunk > length - offset) {
      chunk = length - offset;
    }
    offset += chunk;
  }
  return true;
}

bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t length, bool write) {
  uint64_t flags = interrupts_save_disable();
  bool ok = proc_touch_range_locked(proc, addr, length, write);
  interrupts_restore(flags);
  return ok;
}

bool proc_user_write64(proc_info_p proc, virt_addr_t addr, uint64_t value) {
  return proc_user_copy_out(proc, addr, &value, sizeof(value));
}

// The BSP owns VM metadata. Hold mappings stable from validation
// through the byte copy, including calls resumed from an interruptible wait.
static bool proc_user_copy(proc_info_p proc, uintptr_t user_addr, void* buffer,
                           size_t length, bool to_user) {
  if(!length) { return true; }
  uint64_t flags = interrupts_save_disable();
  proc = proc_group(proc);
  bool ok = proc && buffer && proc_touch_range_locked(proc, user_addr, length, to_user);
  if(ok) {
    phys_addr_t root = proc->address_space_root;
    phys_addr_t original = read_cr3();
    if(original != root) { write_cr3(root); }
    if(to_user) { ok = cpu_copy_user_bytes((void*)user_addr, buffer, length, true) == 0; }
    else { ok = cpu_copy_user_bytes(buffer, (const void*)user_addr, length, false) == 0; }
    if(original != root) { write_cr3(original); }
  }
  interrupts_restore(flags);
  return ok;
}

bool proc_user_copy_in(proc_info_p proc, void* dest, virt_addr_t src, size_t length) {
  return proc_user_copy(proc, src, dest, length, false);
}

bool proc_user_copy_out(proc_info_p proc, virt_addr_t dest, const void* src, size_t length) {
  return proc_user_copy(proc, dest, (void*)src, length, true);
}

static void proc_create_user_with_id(proc_info_p proc, uint32_t pid, const char* name,
                                     const void* code_blob, size_t code_size, void* arg) {
  proc_create_with_id(proc, pid, name, NULL, arg);

  proc->user_mode = true;

  if(code_size == 0) {
    serial_printf("proc_create_user: code blob is empty for process %s\n", name);
    halt();
  }

  phys_addr_t new_root = pmm_clone_kernel_address_space();
  if(new_root == 0) {
    serial_printf("proc_create_user: failed to clone kernel address space\n");
    halt();
  }

  virt_addr_t stack_top = VM_STACK_TOP;

  proc->address_space_root = new_root;
  proc->mmap_base = VM_MMAP_BASE;
  proc->mmap_next = proc->mmap_base;
  proc->mmap_limit = VM_MMAP_LIMIT;

  if(!proc_reserve_main_stack(proc)) {
    serial_printf("proc_create_user: failed to register stack region\n");
    goto fail;
  }

  for(size_t page = 0; page < PROC_INITIAL_STACK_PAGES; page++) {
    phys_addr_t phys = pmm_alloc_pages(1);
    if(phys == 0) {
      serial_printf("proc_create_user: failed to allocate stack page %zu\n", page);
      goto fail;
    }

    void* page_ptr = (void*)physical_to_virtual(phys);
    memset(page_ptr, 0, PAGE_SIZE);

    virt_addr_t page_addr = stack_top - (virt_addr_t)((page + 1u) * PAGE_SIZE);
    if(!pmm_map_page_in_root(new_root, page_addr, phys, true, true)) {
      serial_printf("proc_create_user: failed to map stack page %zu\n", page);
      pmm_free_pages(phys, 1);
      goto fail;
    }

    if(!pmm_set_page_executable(new_root, page_addr, false)) {
      serial_printf("proc_create_user: failed to protect stack frame phys=%lx\n", phys);
      pmm_unmap_page_in_root(new_root, page_addr);
      goto fail;
    }

    vm_region_t* stack_region = vm_region_find(proc, page_addr);
    if(stack_region != NULL) {
      vm_region_note_mapping(stack_region, page_addr, PAGE_SIZE);
    }
  }

  uint64_t entry = 0;
  if(!elf64_load_image(proc, new_root, code_blob, code_size, &entry)) {
    serial_printf("proc_create_user: ELF loading failed for process %s\n", name);
    goto fail;
  }

  proc->cpu_state->rip = entry;
  proc->cpu_state->rdi = (uint64_t)arg;
  proc->cpu_state->rsp = stack_top;
  proc->cpu_state->rbp = stack_top;
  proc->cpu_state->cs = USER_CODE_SEGMENT;
  proc->cpu_state->ss = USER_DATA_SEGMENT;
  proc->cpu_state->rflags = 0x202;
  return;
fail:
  proc_release_user_memory(proc);
  pmm_free_pages(new_root, 1);
  proc->address_space_root = pmm_get_kernel_cr3();
  halt();
}

void proc_create_init(proc_info_p proc, const void* code_blob, size_t code_size) {
  proc_create_user_with_id(proc, PROC_INIT_PID, "init", code_blob, code_size, NULL);
}

void proc_create_user(proc_info_p proc, const char* name, const void* code_blob, size_t code_size, void* arg) {
  proc_create_user_with_id(proc, proc_allocate_id(), name, code_blob, code_size, arg);
}

void proc_execute(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  uint64_t flags = interrupts_save_disable();
  proc->state = PROC_STATE_READY;
  proc->time_slice_remaining_us = proc->quantum_us;
  proc->last_dispatch_us = 0;
  ready_queue_push(proc);
  interrupts_restore(flags);
  SCHED_TRACE("proc_execute: queued process %s (priority %u)\n", proc->name, proc->priority);
}

void scheduler_initialize(void) {
  logk("Initing scheduler");
  current = &kernel_process_info;
  proc_signal_state_initialize(current);
  memset(ready_queues, 0, sizeof(bootstrap_queues));
  sleep_queue_head = NULL;
  scheduler_actions = 0;

  for(uint8_t pr = 0; pr < PROC_PRIORITY_COUNT; pr++) {
    if(scheduler_quantum_table[pr] == 0) {
      scheduler_quantum_table[pr] = scheduler_default_quanta[pr];
    }
  }

  if(current->cpu_state == NULL) {
    current->cpu_state = (cpu_state_t*)kmalloc(sizeof(cpu_state_t));
    if(current->cpu_state == NULL) {
      halt();
    }
  }
  memset(current->cpu_state, 0, sizeof(cpu_state_t));
  current->kernel_rsp = (uint64_t)current->cpu_state;

  current->pid = 0;
  current->address_space_root = pmm_get_kernel_cr3();
  proc_set_priority(current, PROC_PRIO_IDLE);
  current->state = PROC_STATE_RUNNING;
  current->dispatch_count = 1;
  current->last_dispatch_us = scheduler_now_us();

  uint64_t kernel_stack = proc_kernel_stack_top(current);
  if(kernel_stack != 0) {
    tss_update_kernel_stack(kernel_stack);
    syscall_set_kernel_stack(kernel_stack);
  }
  register_timer_callback(scheduler_timer_callback);
  printf(".OK\n");
}

proc_info_p proc_thread_lookup(uint32_t tid) {
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p t = procs[i];
    if(t && t->tid == tid && proc_group(t) == proc_group(current)) { return t; }
  }
  return NULL;
}

long proc_thread_create(uintptr_t entry, uintptr_t routine, uintptr_t arg, size_t stack_size, bool detached) {
  proc_info_p owner = proc_group(current);
  vm_region_t* code = vm_region_find(owner, entry);
  if(!current->user_mode || !code || vm_region_is_guard(code, entry) ||
     !(code->flags & VM_REGION_FLAG_USER) || !(vm_region_access(code, entry) & VM_REGION_FLAG_EXEC)) {
    return -EINVAL;
  }
  if(stack_size < PTHREAD_STACK_MIN || stack_size > SIZE_MAX - PAGE_SIZE) { return -EINVAL; }
  if(owner->group_exiting || owner->exec_requester) { return -EAGAIN; }
  proc_info_p task = kmalloc(sizeof(*task));
  if(!task) { return -EAGAIN; }
  memset(task, 0, sizeof(*task));
  task->group_leader = owner;
  if(!proc_table_insert(task)) { kfree(task); return -EAGAIN; }
  task->stack_pointer = kmalloc(PROC_STACK_SIZE + 15);
  if(!task->stack_pointer) { proc_free_resources(task); return -EAGAIN; }
  task->stack_base = (uintptr_t*)(((uintptr_t)task->stack_pointer + 15) & ~(uintptr_t)15);
  stack_size = (stack_size + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
  void* base = kmmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
  if(base == MAP_FAILED) { proc_free_resources(task); return -EAGAIN; }
  vm_region_find(owner, (uintptr_t)base)->type = VM_REGION_THREAD_STACK;
  task->user_stack_base_vaddr = (uintptr_t)base;
  task->user_stack_size = stack_size;
  task->pid = owner->pid;
  task->tid = proc_allocate_id();
  task->user_mode = true;
  proc_save_fp(task);
  task->thread_detached = detached;
  task->address_space_root = owner->address_space_root;
  memcpy(task->name, owner->name, sizeof(task->name));
  task->signal_blocked = current->signal_blocked;
  proc_prepare_switch_frame(task);
  task->cpu_state->rip = entry;
  task->cpu_state->rsp = (uintptr_t)base + stack_size - 8;
  task->cpu_state->rdi = routine;
  task->cpu_state->rsi = arg;
  task->cpu_state->cs = USER_CODE_SEGMENT;
  task->cpu_state->ss = USER_DATA_SEGMENT;
  task->cpu_state->rflags = 0x202;
  proc_set_priority(task, current->base_priority);
  proc_execute(task);
  return task->tid;
}

long proc_thread_join(uint32_t tid, uintptr_t result, syscall_frame_t* frame) {
  proc_info_p task = proc_thread_lookup(tid);
  if(!task) { return -ESRCH; }
  if(task->thread_detached) { return -EINVAL; }
  if(proc_wait_cycle(current, task)) { return -EDEADLK; }
  for(size_t i = 0; i < PROC_MAX; i++) {
    if(procs[i] && procs[i]->joining == task) { return -EINVAL; }
  }
  current->joining = task;
  while(!task->thread_finished) {
    current->state = PROC_STATE_WAITING;
    proc_request_block();
    proc_switch((cpu_state_p)frame);
    if(proc_signal_has_unblocked(current)) { current->joining = NULL; return -EINTR; }
  }
  current->joining = NULL;
  if(result && !proc_user_copy_out(current, result, &task->thread_result, sizeof(uintptr_t))) {
    return -EFAULT;
  }
  task->thread_detached = true;
  if(task->group_leader) { scheduler_cleanup_process(task); }
  return 0;
}

long proc_thread_detach(uint32_t tid) {
  proc_info_p task = proc_thread_lookup(tid);
  if(!task) { return -ESRCH; }
  if(task->thread_detached) { return -EINVAL; }
  for(size_t i = 0; i < PROC_MAX; i++) {
    if(procs[i] && procs[i]->joining == task) { return -EINVAL; }
  }
  task->thread_detached = true;
  if(task->thread_finished && task->group_leader) { scheduler_cleanup_process(task); }
  return 0;
}

static inline int encode_exit_status(int code) {
  return (code & 0xff) << 8;
}

static inline int encode_signal_status(int signo) {
  return signo & 0x7f;
}

static void proc_become_zombie(proc_info_p owner, int status) {
  if(owner->pid == PROC_INIT_PID) {
    serial_printf("init exited with status %d; system halted\n", status);
    halt();
  }
  if(owner->first_child) {
    proc_info_p init = proc_find_by_pid(PROC_INIT_PID);
    if(!init) { serial_printf("missing init during orphan adoption\n"); halt(); }
    while(owner->first_child) {
      proc_info_p child = owner->first_child;
      owner->first_child = child->sibling_next;
      proc_link_child(init, child);
      if(child->state == PROC_STATE_ZOMBIE || child->stop_status_pending || child->continued_pending) {
        proc_wake_waiting_parent(child);
      }
    }
    owner->children_count = 0;
  }
  owner->state = PROC_STATE_ZOMBIE;
  owner->exit_code = status;
  owner->stopped = owner->stop_status_pending = owner->continued_pending = false;
  proc_wake_waiting_parent(owner);
}

void proc_thread_exit(uintptr_t result) {
  proc_info_p owner = proc_group(current);
  ktls_cleanup(current);
  futex_release_owned(current);
  current->thread_result = result;
  current->thread_finished = true;
  current->joining = NULL;
  if(current->group_leader && current->user_stack_size) {
    vm_unmap(owner, current->user_stack_base_vaddr, current->user_stack_size);
    current->user_stack_size = 0;
  }
  proc_info_p exec = owner->exec_requester;
  if(exec && (exec->state == PROC_STATE_WAITING || exec->state == PROC_STATE_SLEEPING)) {
    proc_mark_ready(exec);
  }
  bool alive = false;
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p t = procs[i];
    if(!t || proc_group(t) != owner) { continue; }
    if(t->joining == current) { proc_mark_ready(t); }
    if(!t->thread_finished) { alive = true; }
  }
  current->state = current->group_leader && current->thread_detached ?
                   PROC_STATE_TERMINATED : PROC_STATE_WAITING;
  if(!alive) {
    for(size_t i = 0; i < PROC_MAX; i++) {
      proc_info_p t = procs[i];
      if(t && t != current && t->group_leader == owner) { scheduler_retire_process(t); }
    }
    if(current != owner) { current->state = PROC_STATE_TERMINATED; }
    proc_become_zombie(owner, owner->group_status);
    serial_printf("proc_exit: Process %s exited with status %d\n", owner->name, owner->exit_code);
  }
  scheduler_actions |= SCHED_ACTION_FORCE;
}

static void proc_exit_with_status(int status) {
  proc_info_p owner = proc_group(current);
  if(!owner->group_exiting) {
    owner->group_exiting = true;
    owner->group_status = current->exit_pending ? current->exit_code : status;
    for(size_t i = 0; i < PROC_MAX; i++) {
      proc_info_p t = procs[i];
      if(t && t != current && proc_group(t) == owner && !t->thread_finished) {
        proc_signal_send(t, SIGKILL);
      }
    }
  }
  current->exit_pending = false;
  proc_thread_exit(0);
}

void proc_exit(int code) {
  proc_exit_with_status(encode_exit_status(code));
}

void proc_exit_signal(int signo) {
  proc_exit_with_status(encode_signal_status(signo));
}

int proc_kill_pid(uint32_t pid, int code) {
  proc_info_p target = proc_find_by_pid(pid);
  if(target == NULL || target == &kernel_process_info) {
    return -ESRCH;
  }

  if(target->pid == PROC_INIT_PID) { return -EPERM; }
  if(target->state == PROC_STATE_ZOMBIE || target->state == PROC_STATE_TERMINATED) {
    return -ESRCH;
  }

  // A task may have siblings or a suspended syscall with registered waiters.
  // Deliver termination on its own stack so each outstanding wait can unwind.
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p sibling = procs[i];
    if(sibling && sibling->group_leader == target) {
      target->group_exiting = true;
      target->group_status = code;
      if(!sibling->thread_finished) { proc_signal_send(sibling, SIGKILL); }
    }
  }
  if(target->thread_finished) { return 0; }
  if(target->group_exiting || target->syscall_defer_signals) {
    target->exit_code = code;
    target->exit_pending = true;
    return proc_signal_send(target, SIGKILL);
  }
  proc_become_zombie(target, code);
  scheduler_actions |= SCHED_ACTION_FORCE;
  return 0;
}
