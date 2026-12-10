#include <errno.h>
#include <menios/thread_debug.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <threads.h>
#include <sys/wait.h>
#include <unistd.h>

static pthread_mutex_t first = PTHREAD_MUTEX_INITIALIZER, second = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint started;

static int debug_scope(pthread_t parent) {
  pid_t pid = fork();
  if(pid < 0) { return 0; }
  if(!pid) {
    struct menios_thread_info only;
    char name[MENIOS_THREAD_NAME_SIZE];
    uintptr_t frames[2];
    int ok = menios_thread_list(&only, 1) == 1 && only.tid == pthread_self() &&
             pthread_getname_np(parent, name, sizeof(name)) == ESRCH &&
             pthread_setname_np(parent, "other") == ESRCH && menios_thread_trace(parent, frames, 2) == -ESRCH &&
             !pthread_setname_np(only.tid, "") && !pthread_getname_np(only.tid, name, sizeof(name)) && !name[0];
    _exit(ok ? 0 : 1);
  }
  int status;
  return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void* debug_worker(void* arg) {
  if(pthread_setname_np(pthread_self(), "profile-worker") || pthread_mutex_lock(&first)) { return (void*)1; }
  atomic_store(&started, 1);
  int rc = pthread_mutex_lock(&second);
  if(!rc) { pthread_mutex_unlock(&second); }
  pthread_mutex_unlock(&first);
  return (void*)(intptr_t)rc;
}

int thread_debug_check(void) {
  pthread_t t, self = pthread_self();
  struct menios_thread_info tasks[16];
  char name[MENIOS_THREAD_NAME_SIZE];
  uintptr_t frames[MENIOS_THREAD_TRACE_MAX];
  if(pthread_mutex_lock(&second) || pthread_create(&t, NULL, debug_worker, NULL)) { return 0; }
  while(!atomic_load(&started)) { thrd_yield(); }
  int inspecting = 0;
  for(unsigned attempt = 0; !inspecting && attempt < 500; ++attempt) {
    thrd_yield();
    int count = menios_thread_list(tasks, 16);
    if(count != 2) { break; }
    for(int i = 0; i < count; ++i) {
      if(tasks[i].tid == t && tasks[i].waiting_for == self && tasks[i].waiting_address == (uintptr_t)&second &&
         tasks[i].syscalls && tasks[i].dispatches && tasks[i].waits && tasks[i].stack_size) { inspecting = 1; }
    }
  }
  int ok = inspecting && menios_thread_list(NULL, 0) == 2 &&
           !pthread_getname_np(t, name, sizeof(name)) && !strcmp(name, "profile-worker") &&
           pthread_getname_np(t, name, 3) == ERANGE && pthread_setname_np(t, "abcdefghijklmnopqrstuvwxyz0123456789") == ERANGE &&
           menios_thread_trace(t, frames, MENIOS_THREAD_TRACE_MAX) >= 2;
  if(inspecting && pthread_mutex_lock(&first) != EDEADLK) { ok = 0; }
  pthread_mutex_unlock(&second);
  void* result;
  if(pthread_join(t, &result) || result || menios_thread_trace(t, frames, 1) != -ESRCH ||
     pthread_getname_np(t, name, sizeof(name)) != ESRCH ||
     menios_thread_list(tasks, 1) != 1 || !tasks[0].deadlocks || tasks[0].last_deadlock_owner != t) { ok = 0; }
  struct menios_lock_sample samples[MENIOS_THREAD_LOCK_SAMPLES];
  int n = menios_lock_samples(samples, MENIOS_THREAD_LOCK_SAMPLES);
  for(int i = 0; i < n; ++i) {
    if(samples[i].address == (uintptr_t)&second && samples[i].waits && samples[i].max_ns &&
       samples[i].total_ns >= samples[i].max_ns) { return ok && debug_scope(self); }
  }
  return 0;
}
