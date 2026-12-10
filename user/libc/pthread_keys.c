#include <menios/pthread_internal.h>
#include <errno.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>

static struct {
  unsigned generation;
  void (*destructor)(void*);
  int allocated;
} keys[PTHREAD_KEYS_MAX];
static atomic_flag lock = ATOMIC_FLAG_INIT;

static void lock_keys(void) {
  while(atomic_flag_test_and_set_explicit(&lock, memory_order_acquire)) {
    __asm__ volatile("pause");
  }
}

static void unlock_keys(void) { atomic_flag_clear_explicit(&lock, memory_order_release); }

static int live_key(pthread_key_t key) {
  unsigned slot = key % PTHREAD_KEYS_MAX;
  return keys[slot].allocated && keys[slot].generation == key / PTHREAD_KEYS_MAX;
}

int pthread_key_create(pthread_key_t* key, void (*destructor)(void*)) {
  if(!key) { return EINVAL; }
  lock_keys();
  for(unsigned i = 0; i < PTHREAD_KEYS_MAX; i++) {
    if(!keys[i].allocated && keys[i].generation <= (UINT_MAX - i) / PTHREAD_KEYS_MAX) {
      keys[i].allocated = 1;
      keys[i].destructor = destructor;
      *key = keys[i].generation * PTHREAD_KEYS_MAX + i;
      unlock_keys();
      return 0;
    }
  }
  unlock_keys();
  return EAGAIN;
}

int pthread_key_delete(pthread_key_t key) {
  lock_keys();
  if(!live_key(key)) { unlock_keys(); return EINVAL; }
  unsigned i = key % PTHREAD_KEYS_MAX;
  keys[i].allocated = 0;
  keys[i].destructor = NULL;
  keys[i].generation++;
  unlock_keys();
  return 0;
}

int pthread_setspecific(pthread_key_t key, const void* value) {
  struct pthread_context* ctx = __menios_pthread_context();
  lock_keys();
  int valid = live_key(key);
  unlock_keys();
  if(!valid) { return EINVAL; }
  if(!ctx->values) {
    if(!value) { return 0; }
    int saved_errno = errno;
    ctx->values = calloc(PTHREAD_KEYS_MAX, sizeof(*ctx->values));
    errno = saved_errno;
    if(!ctx->values) { return ENOMEM; }
  }
  ctx->values[key % PTHREAD_KEYS_MAX] = (struct pthread_value){key, (void*)value};
  return 0;
}

void* pthread_getspecific(pthread_key_t key) {
  struct pthread_context* ctx = __menios_pthread_context();
  if(!ctx->values) { return NULL; }
  struct pthread_value* slot = &ctx->values[key % PTHREAD_KEYS_MAX];
  lock_keys();
  void* val = live_key(key) && slot->key == key ? slot->value : NULL;
  unlock_keys();
  return val;
}

void __menios_pthread_destroy_values(struct pthread_context* ctx) {
  if(!ctx->values) { return; }
  for(unsigned pass = 0; pass < PTHREAD_DESTRUCTOR_ITERATIONS; pass++) {
    int called = 0;
    for(unsigned i = 0; i < PTHREAD_KEYS_MAX; i++) {
      struct pthread_value* slot = &ctx->values[i];
      if(!slot->value) { continue; }
      lock_keys();
      void (*destructor)(void*) = live_key(slot->key) ? keys[i].destructor : NULL;
      unlock_keys();
      void* value = slot->value;
      slot->value = NULL;
      if(destructor) { destructor(value); called = 1; }
    }
    if(!called) { break; }
  }
  free(ctx->values);
  ctx->values = NULL;
}
