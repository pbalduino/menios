#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <threads.h>
#include <unistd.h>

static pthread_barrier_t barrier;
static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static pthread_spinlock_t spin;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static unsigned shared_count, serial_count, initialized;
static struct timespec past;

static void initialize(void) { ++initialized; }
static void* phases(void* arg) {
  for(int i = 0; i < 12; ++i) {
    if(pthread_once(&once, initialize) || pthread_rwlock_wrlock(&rw)) { return (void*)1; }
    ++shared_count;
    if(pthread_rwlock_tryrdlock(&rw) != EBUSY || pthread_rwlock_unlock(&rw)) { return (void*)1; }
    int rc = pthread_barrier_wait(&barrier);
    if(rc == PTHREAD_BARRIER_SERIAL_THREAD) {
      pthread_spin_lock(&spin);
      ++serial_count;
      pthread_spin_unlock(&spin);
    } else if(rc) { return (void*)1; }
  }
  return NULL;
}
int sync_phases_check(void) {
  if(pthread_barrier_init(&barrier, NULL, 0) != EINVAL || pthread_barrier_init(&barrier, NULL, 2) ||
     pthread_barrier_timedwait(&barrier, &past) != ETIMEDOUT || pthread_spin_init(&spin, 0) ||
     pthread_spin_trylock(&spin) || pthread_spin_trylock(&spin) != EBUSY || pthread_spin_unlock(&spin) ||
     pthread_rwlock_rdlock(&rw) || pthread_rwlock_timedwrlock(&rw, &past) != ETIMEDOUT ||
     pthread_rwlock_rdlock(&rw) || pthread_rwlock_unlock(&rw) || pthread_rwlock_unlock(&rw)) { return 0; }
  pthread_t thread;
  void* result;
  return !pthread_create(&thread, NULL, phases, NULL) && !phases(NULL) &&
         !pthread_join(thread, &result) && !result && shared_count == 24 && initialized == 1 &&
         serial_count == 12 && !pthread_barrier_destroy(&barrier) && !pthread_rwlock_destroy(&rw) &&
         !pthread_spin_destroy(&spin);
}

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static atomic_int entered, unlocked;
static int go;
static void cleanup(void* arg) { atomic_store(&unlocked, pthread_mutex_unlock(&mutex) == 0); }
static void* condition_worker(void* arg) {
  pthread_mutex_lock(&mutex);
  pthread_cleanup_push(cleanup, NULL);
  atomic_store(&entered, 1);
  while(!go) { if(pthread_cond_wait(&cond, &mutex)) { break; } }
  pthread_cleanup_pop(1);
  return NULL;
}
int sync_condition_check(void) {
  for(int cancel = 0; cancel < 2; ++cancel) {
    pthread_t t;
    atomic_store(&entered, 0);
    atomic_store(&unlocked, 0);
    go = 0;
    if(pthread_create(&t, NULL, condition_worker, NULL)) { return 0; }
    while(!atomic_load(&entered)) { thrd_yield(); }
    if(pthread_mutex_lock(&mutex)) { return 0; }
    if(cancel) { if(pthread_cancel(t)) { return 0; } }
    else { go = 1; pthread_cond_signal(&cond); }
    pthread_mutex_unlock(&mutex);
    void* result;
    if(pthread_join(t, &result) || result != (cancel ? PTHREAD_CANCELED : NULL) ||
       !atomic_load(&unlocked)) { return 0; }
  }
  return !pthread_mutex_lock(&mutex) && pthread_cond_timedwait(&cond, &mutex, &past) == ETIMEDOUT &&
         !pthread_mutex_unlock(&mutex) && !pthread_cond_destroy(&cond);
}

int sync_robust_check(void) {
  int id = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
  if(id < 0) { return 0; }
  pthread_mutex_t* m = shmat(id, NULL, 0);
  if(m == (void*)-1) { return 0; }
  pthread_mutexattr_t a;
  if(pthread_mutexattr_init(&a) || pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED) ||
     pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST) ||
     pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT) || pthread_mutex_init(m, &a)) { return 0; }
  for(int repair = 1; repair >= 0; --repair) {
    pid_t child = fork();
    if(child == 0) {
      // A different attachment address resolves to the same underlying word.
      pthread_mutex_t* other = shmat(id, NULL, 0);
      if(other == (void*)-1 || other == m || pthread_mutex_lock(other) || shmdt(other)) { _exit(1); }
      _exit(0);
    }
    int status;
    if(child < 0 || waitpid(child, &status, 0) != child || status ||
       pthread_mutex_lock(m) != EOWNERDEAD) { return 0; }
    if(repair && pthread_mutex_consistent(m)) { return 0; }
    if(pthread_mutex_unlock(m)) { return 0; }
  }
  int ok = pthread_mutex_lock(m) == ENOTRECOVERABLE &&
           !pthread_mutex_destroy(m) && !pthread_mutexattr_destroy(&a);
  shmctl(id, IPC_RMID, NULL);
  shmdt(m);
  return ok;
}
