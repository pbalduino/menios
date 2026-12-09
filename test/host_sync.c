#include "host_sync.h"
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

static void check(int error) {
  if(error != 0) {
    fprintf(stderr, "host synchronization failed: %d\n", error);
    abort();
  }
}
void* host_mutex_create(void) {
  pthread_mutex_t* mutex = malloc(sizeof(*mutex));
  if(mutex == NULL) { abort(); }
  check(pthread_mutex_init(mutex, NULL));
  return mutex;
}
void* host_cond_create(void) {
  pthread_cond_t* cond = malloc(sizeof(*cond));
  if(cond == NULL) { abort(); }
  check(pthread_cond_init(cond, NULL));
  return cond;
}
void host_mutex_destroy(void* mutex) {
  check(pthread_mutex_destroy(mutex));
  free(mutex);
}
void host_cond_destroy(void* cond) {
  check(pthread_cond_destroy(cond));
  free(cond);
}
void host_lock(void* mutex) { check(pthread_mutex_lock(mutex)); }
void host_unlock(void* mutex) { check(pthread_mutex_unlock(mutex)); }
void host_wait(void* cond, void* mutex) {
  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += 10;
  check(pthread_cond_timedwait(cond, mutex, &deadline));
}
void host_broadcast(void* cond) { check(pthread_cond_broadcast(cond)); }
void* host_start(void* (*entry)(void*), void* arg) {
  pthread_t* thread = malloc(sizeof(*thread));
  if(thread == NULL) { abort(); }
  check(pthread_create(thread, NULL, entry, arg));
  return thread;
}
void host_join(void* thread) {
  check(pthread_join(*(pthread_t*)thread, NULL));
  free(thread);
}
