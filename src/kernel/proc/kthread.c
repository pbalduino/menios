#include <kernel/smp_scheduler.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/proc.h>
#include <kernel/thread.h>
#include <kernel/tsc.h>

#include <errno.h>
#include <string.h>

static void kthread_mark_finished(kthread_t* thread, int exit_code) {
  kmutex_lock(&thread->lock);
  thread->exit_code = exit_code;
  thread->finished = true;
  kcondvar_broadcast(&thread->cond);
  kmutex_unlock(&thread->lock);
}

void kthread_execute(void* arg) {
  kthread_t* thread = (kthread_t*)arg;
  int res = -EINVAL;

  if(thread->entrypoint != NULL) {
    res = thread->entrypoint(thread->arguments);
  }

  kthread_mark_finished(thread, res);
  kexit(res);
}

int kthread_create(kthread_t* thread, const char* name, int (*entrypoint)(void *), void* arg) {
  if(thread == NULL || name == NULL || entrypoint == NULL) {
    return -EINVAL;
  }

  if(thread->proc != NULL) {
    return -EBUSY;
  }

  kmutex_init(&thread->lock);
  kcondvar_init(&thread->cond);
  thread->name = name;
  thread->entrypoint = entrypoint;
  thread->arguments = arg;
  thread->proc = NULL;
  thread->on_ap = false;
  thread->finished = false;
  thread->joined = false;
  thread->exit_code = 0;

  proc_info_p proc = kmalloc(sizeof(proc_info_t));
  if(proc == NULL) {
    return -ENOMEM;
  }

  memzero(proc, sizeof(proc_info_t));
  thread->proc = proc;

  proc_create(proc, thread->name, kthread_execute, thread);
  proc_execute(proc);
  return 0;
}

void ksleep(uint64_t milliseconds) {
  if(!milliseconds) { return; }
#ifdef MENIOS_KERNEL
  if(smp_thread_active()) { smp_thread_sleep(milliseconds); return; }
#endif
  uint64_t now = unix_time_us();
  uint64_t deadline = milliseconds > (UINT64_MAX - now) / 1000 ?
                      UINT64_MAX : now + milliseconds * 1000;
  // ACPI may request a delay before the scheduler or its interrupts are live.
  if(!current || current == &kernel_process_info) {
    while((uint64_t)unix_time_us() < deadline) { __asm__ volatile("pause"); }
    return;
  }
  uint64_t flags = interrupts_save_disable();
  while((uint64_t)unix_time_us() < deadline) {
    proc_park_until(deadline);
    do { __asm__ volatile("sti; hlt; cli" ::: "memory"); }
    while(current->state == PROC_STATE_SLEEPING);
  }
  interrupts_restore(flags);
}

void kexit(int code) {
#ifdef MENIOS_KERNEL
  if(smp_thread_active()) { smp_thread_exit(code); }
#endif
  proc_exit(code);
  enable_interrupts();
  for(;;) {
    asm volatile("hlt");
  }
}

int kthread_join(kthread_t* thread) {
  if(thread == NULL) {
    return -EINVAL;
  }

#ifdef MENIOS_KERNEL
  if(thread->on_ap) { return smp_thread_join(thread); }
#endif
  kmutex_lock(&thread->lock);

  if(thread->proc == NULL) {
    kmutex_unlock(&thread->lock);
    return -EINVAL;
  }

  if(thread->joined) {
    kmutex_unlock(&thread->lock);
    return -EINVAL;
  }

  while(!thread->finished) {
    kcondvar_wait(&thread->cond, &thread->lock);
  }

  thread->joined = true;
  thread->proc = NULL;
  int exit_code = thread->exit_code;
  kmutex_unlock(&thread->lock);
  return exit_code;
}
