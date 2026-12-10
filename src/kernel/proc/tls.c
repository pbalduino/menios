#include <errno.h>
#include <kernel/kernel.h>
#include <kernel/proc.h>
#include <kernel/spinlock.h>
#include <kernel/tls.h>

// A generation tags each slot. Deletion cannot race a live binding or callback.
static struct key_slot {
  uint64_t key;
  uint64_t generation;
  unsigned bindings;
  void (*destroy)(void*);
} keys[KTLS_KEYS_MAX];
static spinlock_t registry;

int ktls_alloc(ktls_key_t* out, void (*destroy)(void*)) {
  if(!out) { return -EINVAL; }
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&registry);
  int rc = -EAGAIN;
  for(unsigned i = 0; i < KTLS_KEYS_MAX; ++i) {
    struct key_slot* slot = &keys[i];
    if(slot->key || slot->generation >= UINT64_MAX / KTLS_KEYS_MAX) { continue; }
    ktls_key_t key = ++slot->generation * KTLS_KEYS_MAX + i;
    slot->destroy = destroy;
    __atomic_store_n(&slot->key, key, __ATOMIC_RELEASE);
    *out = key;
    rc = 0;
    break;
  }
  spinlock_unlock(&registry);
  interrupts_restore(flags);
  return rc;
}

int ktls_free(ktls_key_t key) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&registry);
  struct key_slot* slot = &keys[key % KTLS_KEYS_MAX];
  int rc = 0;
  if(!key || slot->key != key) { rc = -EINVAL; }
  else if(slot->bindings) { rc = -EBUSY; }
  else { __atomic_store_n(&slot->key, 0, __ATOMIC_RELEASE); }
  spinlock_unlock(&registry);
  interrupts_restore(flags);
  return rc;
}

void* ktls_get(ktls_key_t key) {
  unsigned i = key % KTLS_KEYS_MAX;
  if(!key || !current || __atomic_load_n(&keys[i].key, __ATOMIC_ACQUIRE) != key) { return NULL; }
  return current->ktls.values[i];
}

int ktls_set(ktls_key_t key, void* value) {
  if(!current || current->ktls.closing) { return -EINVAL; }
  unsigned i = key % KTLS_KEYS_MAX;
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&registry);
  int rc = 0;
  if(!key || keys[i].key != key) { rc = -EINVAL; }
  else {
    void** binding = &current->ktls.values[i];
    if(!*binding && value) { ++keys[i].bindings; }
    if(*binding && !value) { --keys[i].bindings; }
    *binding = value;
  }
  spinlock_unlock(&registry);
  interrupts_restore(flags);
  return rc;
}

void ktls_cleanup(proc_info_p task) {
  if(task->ktls.closing) { return; }
  task->ktls.closing = true;
  for(unsigned i = 0; i < KTLS_KEYS_MAX; ++i) {
    void* value = task->ktls.values[i];
    if(!value) { continue; }
    task->ktls.values[i] = NULL;
    // The binding pins the slot and its destructor until the callback returns.
    if(keys[i].destroy) { keys[i].destroy(value); }
    uint64_t flags = interrupts_save_disable();
    spinlock_lock(&registry);
    --keys[i].bindings;
    spinlock_unlock(&registry);
    interrupts_restore(flags);
  }
}
