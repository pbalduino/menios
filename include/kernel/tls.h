#ifndef MENIOS_KERNEL_TLS_H
#define MENIOS_KERNEL_TLS_H

#include <types.h>

#define KTLS_KEYS_MAX 32
typedef uint64_t ktls_key_t;
struct proc_info_t;
struct ktls_storage {
  void* values[KTLS_KEYS_MAX];
  bool closing;
};

int ktls_alloc(ktls_key_t* key, void (*destroy)(void*));
int ktls_free(ktls_key_t key);
void* ktls_get(ktls_key_t key);
int ktls_set(ktls_key_t key, void* value);
void ktls_cleanup(struct proc_info_t* task);
#endif
