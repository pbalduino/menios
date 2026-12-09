#ifndef MENIOS_TEST_HOST_SYNC_H
#define MENIOS_TEST_HOST_SYNC_H
/* Opaque pthread adapters keep host headers separate from the kernel ABI. */
void* host_mutex_create(void);
void* host_cond_create(void);
void host_mutex_destroy(void* mutex);
void host_cond_destroy(void* cond);
void host_lock(void* mutex);
void host_unlock(void* mutex);
void host_wait(void* cond, void* mutex);
void host_broadcast(void* cond);
void* host_start(void* (*entry)(void*), void* arg);
void host_join(void* thread);
#endif
