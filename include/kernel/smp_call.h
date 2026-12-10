#ifndef MENIOS_KERNEL_SMP_CALL_H
#define MENIOS_KERNEL_SMP_CALL_H

#include <stdbool.h>
#include <stddef.h>

// Zero-initialize a call and retain it and its argument until completion.
// Functions run on the target AP with IRQs masked and must not sleep.
struct smp_call {
  void (*function)(void*);
  void* argument;
  struct smp_call* next;
  bool busy;
};
int smp_call_submit(size_t cpu, struct smp_call* call, void (*fn)(void*), void* argument);
static inline bool smp_call_done(const struct smp_call* call) {
  return !__atomic_load_n(&call->busy, __ATOMIC_ACQUIRE);
}
#endif
