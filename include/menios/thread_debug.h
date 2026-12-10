#ifndef MENIOS_THREAD_DEBUG_H
#define MENIOS_THREAD_DEBUG_H
#include <stdint.h>
#include <stddef.h>

#define MENIOS_THREAD_NAME_SIZE 32
#define MENIOS_THREAD_TRACE_MAX 32
#define MENIOS_THREAD_LOCK_SAMPLES 32

struct menios_thread_info {
  uint32_t tid, pid, state, base_priority, priority, waiting_for, last_deadlock_owner;
  uint64_t cpu_us, dispatches, syscalls, user_page_faults, waits, wait_ns, deadlocks;
  uintptr_t stack_base, stack_size, stack_pointer, instruction, waiting_address;
  char name[MENIOS_THREAD_NAME_SIZE];
};

struct menios_lock_sample {
  uintptr_t address;
  uint64_t waits, total_ns, max_ns;
};

#ifndef MENIOS_KERNEL
#ifdef __cplusplus
extern "C" {
#endif
/* Snapshot functions return a count, or a negative errno on error. */
int menios_thread_list(struct menios_thread_info* threads, size_t capacity);
int menios_thread_trace(unsigned tid, uintptr_t* frames, size_t capacity);
int menios_lock_samples(struct menios_lock_sample* locks, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
#endif
