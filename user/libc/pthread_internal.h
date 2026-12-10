#ifndef MENIOS_PTHREAD_INTERNAL_H
#define MENIOS_PTHREAD_INTERNAL_H
#include <pthread.h>

struct pthread_value {
  pthread_key_t key;
  void* value;
};

struct pthread_context {
  struct pthread_context* self; // x86-64 FS:0
  struct __menios_cleanup* cleanup;
  struct pthread_value* values;
};

struct pthread_context* __menios_pthread_context(void);
void __menios_pthread_destroy_values(struct pthread_context* ctx);
#endif
