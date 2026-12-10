#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static pthread_key_t key;
static pthread_t main_tid;
static pid_t process;
static int pipefd[2];
static atomic_int cleaned;
static atomic_int destroyed;

static void cleanup(void* arg) { atomic_fetch_add(&cleaned, (intptr_t)arg); }
static void destructor(void* arg) { atomic_fetch_add(&destroyed, (intptr_t)arg); }

static void* worker(void* arg) {
  if(pthread_equal(pthread_self(), main_tid) || getpid() != process ||
     pthread_join(pthread_self(), NULL) != EDEADLK ||
     pthread_getspecific(key) || pthread_setspecific(key, (void*)3) ||
     pthread_getspecific(key) != (void*)3) { return NULL; }
  pthread_cleanup_push(cleanup, (void*)2);
  if(write(pipefd[1], "t", 1) != 1 || close(pipefd[1])) { pthread_exit(NULL); }
  *(int*)arg = 109;
  pthread_exit(arg);
  pthread_cleanup_pop(0);
  return NULL;
}

static atomic_int parked;
static atomic_int gate;
static void* cancellable(void* arg) {
  int asynchronous = (intptr_t)arg;
  pthread_cleanup_push(cleanup, (void*)7);
  if(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL) ||
     pthread_setcanceltype(asynchronous ? PTHREAD_CANCEL_ASYNCHRONOUS : PTHREAD_CANCEL_DEFERRED, NULL)) {
    pthread_exit(NULL);
  }
  atomic_store(&parked, 1);
  while(!atomic_load(&gate)) { __asm__ volatile("pause"); }
  pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
  for(;;) {
    if(!asynchronous) { pthread_testcancel(); }
  }
  pthread_cleanup_pop(0);
  return NULL;
}

static void* signal_worker(void* arg) {
  sigset_t old, wanted;
  sigemptyset(&wanted);
  sigaddset(&wanted, SIGTERM);
  if(pthread_sigmask(SIG_BLOCK, &wanted, &old) || sigismember(&old, SIGTERM) != 1) { return NULL; }
  atomic_store(&parked, 1);
  int signo = 0;
  if(sigwait(&wanted, &signo) || signo != SIGTERM) { return NULL; }
  return arg;
}

static void* detached_worker(void* arg) {
  while(!atomic_load(&gate)) { __asm__ volatile("pause"); }
  return arg;
}

static void* identity(void* arg) {
  unsigned csr;
  __asm__ volatile("stmxcsr %0" : "=m"(csr));
  csr ^= 1u << 13;
  __asm__ volatile("ldmxcsr %0" : : "m"(csr));
  return arg;
}

static int capacity_case(void) {
  pthread_t workers[32];
  unsigned n = 0;
  int rc = 0;
  atomic_store(&gate, 0);
  while(n < 32 && !(rc = pthread_create(&workers[n], NULL, detached_worker, NULL))) { n++; }
  atomic_store(&gate, 1);
  int ok = n > 0 && rc == EAGAIN;
  for(unsigned i = 0; i < n; i++) {
    if(pthread_join(workers[i], NULL)) { ok = 0; }
  }
  return ok;
}

static void* replace_process(void* arg) {
  char* const argv[] = {"/bin/true", NULL};
  execv(argv[0], argv);
  _exit(77);
}

static int worker_exec_case(void) {
  pid_t pid = fork();
  if(!pid) {
    pthread_t t;
    if(pthread_create(&t, NULL, replace_process, NULL)) { _exit(78); }
    pthread_join(t, NULL);
    _exit(79);
  }
  int status = 0;
  return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int pthread_check(void) {
  pthread_attr_t attr;
  int detach;
  size_t size;
  if(pthread_attr_init(&attr) || pthread_attr_getdetachstate(&attr, &detach) ||
     detach != PTHREAD_CREATE_JOINABLE || pthread_attr_getstacksize(&attr, &size) ||
     size < PTHREAD_STACK_MIN || pthread_attr_setstacksize(&attr, 1) != EINVAL ||
     pthread_attr_setstacksize(&attr, 64 * 1024)) { return 0; }
  main_tid = pthread_self();
  process = getpid();
  if(pipe(pipefd) || pthread_key_create(&key, destructor) || pthread_setspecific(key, (void*)1)) { return 0; }
  int* shared = malloc(sizeof(*shared));
  if(!shared) { return 0; }
  *shared = 0;
  pthread_t thread;
  if(pthread_create(&thread, &attr, worker, shared)) { return 0; }
  void* value = NULL;
  char byte;
  int ok = !pthread_join(thread, &value) && value == shared && *shared == 109 &&
           pthread_join(thread, NULL) == ESRCH && pthread_getspecific(key) == (void*)1 &&
           atomic_load(&cleaned) == 2 && atomic_load(&destroyed) == 3 &&
           read(pipefd[0], &byte, 1) == 1 && byte == 't' && read(pipefd[0], &byte, 1) == 0;
  close(pipefd[0]);
  free(shared);
  if(!ok || pthread_key_delete(key)) { return 0; }
  unsigned original, observed;
  __asm__ volatile("stmxcsr %0" : "=m"(original));
  for(unsigned i = 0; i < 32; i++) {
    if(pthread_create(&thread, &attr, identity, &attr) ||
       pthread_join(thread, &value) || value != &attr) { return 0; }
  }
  __asm__ volatile("stmxcsr %0" : "=m"(observed));
  if(original != observed) { return 0; }
  for(int async = 0; async < 2; async++) {
    atomic_store(&parked, 0);
    atomic_store(&gate, 0);
    if(pthread_create(&thread, NULL, cancellable, (void*)(intptr_t)async)) { return 0; }
    while(!atomic_load(&parked)) { __asm__ volatile("pause"); }
    if(pthread_cancel(thread)) { return 0; }
    atomic_store(&gate, 1);
    if(pthread_join(thread, &value) || value != PTHREAD_CANCELED) { return 0; }
  }
  sigset_t old, wanted;
  sigemptyset(&wanted);
  sigaddset(&wanted, SIGTERM);
  atomic_store(&parked, 0);
  if(pthread_sigmask(SIG_BLOCK, &wanted, &old) ||
     pthread_create(&thread, NULL, signal_worker, &attr) ||
     pthread_sigmask(SIG_SETMASK, &old, NULL)) { return 0; }
  while(!atomic_load(&parked)) { __asm__ volatile("pause"); }
  if(pthread_kill(thread, SIGTERM) || pthread_join(thread, &value) || value != &attr) { return 0; }

  for(int detached = 0; detached < 2; detached++) {
    atomic_store(&gate, 0);
    if(pthread_attr_setdetachstate(&attr, detached ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE) ||
       pthread_create(&thread, &attr, detached_worker, NULL)) { return 0; }
    if(!detached && pthread_detach(thread)) { return 0; }
    if(pthread_join(thread, NULL) != EINVAL) { return 0; }
    atomic_store(&gate, 1);
    while(pthread_kill(thread, 0) == 0) { __asm__ volatile("pause"); }
  }
  return atomic_load(&cleaned) == 16 && pthread_attr_destroy(&attr) == 0 && capacity_case() && worker_exec_case();
}
