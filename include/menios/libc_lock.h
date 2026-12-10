#ifndef MENIOS_LIBC_LOCK_H
#define MENIOS_LIBC_LOCK_H

#include <stdatomic.h>

static inline void libc_lock(atomic_flag* lock) {
  while(atomic_flag_test_and_set_explicit(lock, memory_order_acquire)) {
    __asm__ volatile("pause");
  }
}

static inline void libc_unlock(atomic_flag* lock) {
  atomic_flag_clear_explicit(lock, memory_order_release);
}
#endif
