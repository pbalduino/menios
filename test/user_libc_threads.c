#include <errno.h>
#include <locale.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <threads.h>
#include <unistd.h>

struct worker_args {
  FILE* stream;
  int id;
  atomic_int ready;
  int* error_address;
};
static _Thread_local unsigned tls_value = 42;
static _Thread_local _Alignas(64) unsigned char tls_zero[71];
static atomic_int release_workers;
static atomic_int records;
#define RECORDS 24

static void* libc_worker(void* arg) {
  struct worker_args* w = arg;
  int ok = ftrylockfile(w->stream) != 0;
  if(!ok) { funlockfile(w->stream); }
  locale_t locale = newlocale(LC_ALL_MASK, "C", NULL);
  if(!locale || uselocale(locale) != LC_GLOBAL_LOCALE) { ok = 0; }
  if(tls_value != 42 || tls_zero[70] || ((uintptr_t)tls_zero % 64)) { ok = 0; }
  tls_zero[70] = w->id + 1;
  tls_value = w->id;
  char* saved = getenv("THREAD_TEST");
  time_t stamp = (time_t)w->id * 86400;
  struct tm* date = gmtime(&stamp);
  char tokens[] = "first:last";
  char* first = strtok(tokens, ":");
  if(!first || strcmp(first, "first")) { ok = 0; }
  w->error_address = &errno;
  errno = 110 + w->id;
  atomic_store(&w->ready, 1);
  while(!atomic_load(&release_workers)) { __asm__ volatile("pause"); }
  if(tls_value != (unsigned)w->id || tls_zero[70] != w->id + 1) { ok = 0; }
  if(errno != 110 + w->id || !date || date->tm_mday != w->id + 1 ||
     !saved || strcmp(saved, "before")) { ok = 0; }
  if(uselocale(NULL) != locale || uselocale(LC_GLOBAL_LOCALE) != locale ||
     strcoll_l("a", "b", locale) >= 0) { ok = 0; }
  freelocale(locale);
  char* second = strtok(NULL, ":");
  if(!second || strcmp(second, "last")) { ok = 0; }
  for(unsigned i = 0; i < RECORDS; i++) {
    size_t n = 32 + (i * 811) % 8192;
    unsigned char* block = malloc(n);
    if(!block) { return NULL; }
    memset(block, w->id, n);
    unsigned char* grown = realloc(block, n + 17);
    if(!grown) { free(block); return NULL; }
    if(grown[0] != w->id || grown[n - 1] != w->id) { ok = 0; }
    free(grown);
    flockfile(w->stream);
    if(ftrylockfile(w->stream) != 0) { ok = 0; }
    else { funlockfile(w->stream); }
    if(fputc('A' + w->id, w->stream) == EOF || fputs(" record\n", w->stream) == EOF) { ok = 0; }
    funlockfile(w->stream);
    atomic_fetch_add(&records, 1);
  }
  unsigned seed = 123, copy = 123;
  char message[40];
  if(rand_r(&seed) != rand_r(&copy) || seed != copy || strerror_r(EINVAL, message, sizeof(message)) ||
     strcmp(message, strerror(EINVAL)) || !setlocale(LC_ALL, "POSIX")) { ok = 0; }
  return ok ? w : NULL;
}

static void* blocked_reader(void* arg) {
  char ch;
  fread(&ch, 1, 1, arg);
  return NULL;
}

static int cancelled_read_releases_stream(void) {
  int fds[2];
  if(pipe(fds)) { return 0; }
  FILE* input = fdopen(fds[0], "r");
  if(!input) { close(fds[0]); close(fds[1]); return 0; }
  pthread_t reader;
  int ok = pthread_create(&reader, NULL, blocked_reader, input) == 0;
  if(ok) {
    while(ftrylockfile(input) == 0) { funlockfile(input); }
    void* result = NULL;
    ok = !pthread_cancel(reader) && !pthread_join(reader, &result) && result == PTHREAD_CANCELED;
    if(ftrylockfile(input) != 0) { close(fds[1]); return 0; }
    funlockfile(input);
  }
  fclose(input);
  close(fds[1]);
  return ok;
}

static mtx_t c11_mutex;
static cnd_t c11_condition;
static once_flag c11_once = ONCE_FLAG_INIT;
static tss_t c11_key;
static int initialized, signalled;
static atomic_int destructors;
static void once_init(void) { initialized++; }
static void tss_cleanup(void* value) { atomic_fetch_add(&destructors, *(int*)value); }

static int c11_worker(void* arg) {
  call_once(&c11_once, once_init);
  if(tss_set(c11_key, arg) != thrd_success || tss_get(c11_key) != arg ||
     mtx_lock(&c11_mutex) != thrd_success) { return -1; }
  signalled = 1;
  cnd_signal(&c11_condition);
  mtx_unlock(&c11_mutex);
  return -17;
}

static int c11_threads(void) {
  thrd_t thread;
  int one = 1, result = 0;
  if(mtx_init(&c11_mutex, mtx_recursive | mtx_timed) != thrd_success ||
     cnd_init(&c11_condition) != thrd_success || tss_create(&c11_key, tss_cleanup) != thrd_success) { return 0; }
  call_once(&c11_once, once_init);
  if(mtx_lock(&c11_mutex) || mtx_trylock(&c11_mutex) || mtx_unlock(&c11_mutex)) { return 0; }
  struct timespec deadline = {0};
  if(cnd_timedwait(&c11_condition, &c11_mutex, &deadline) != thrd_timedout ||
     thrd_create(&thread, c11_worker, &one) != thrd_success) { return 0; }
  if(!timespec_get(&deadline, TIME_UTC)) { return 0; }
  deadline.tv_sec += 5;
  while(!signalled && cnd_timedwait(&c11_condition, &c11_mutex, &deadline) == thrd_success) {}
  mtx_unlock(&c11_mutex);
  int ok = !thrd_join(thread, &result) && result == -17 && initialized == 1 && signalled &&
           atomic_load(&destructors) == 1;
  tss_delete(c11_key);
  cnd_destroy(&c11_condition);
  mtx_destroy(&c11_mutex);
  return ok;
}

int libc_threads_check(void) {
  const char* path = "/tmp/pthread-libc";
  FILE* stream = fopen(path, "w+");
  if(!stream || setenv("THREAD_TEST", "before", 1)) { return 0; }
  struct worker_args w[2] = {{.stream = stream, .id = 0}, {.stream = stream, .id = 1}};
  pthread_t workers[2];
  unsigned started = 0;
  flockfile(stream);
  for(; started < 2; started++) {
    if(pthread_create(&workers[started], NULL, libc_worker, &w[started])) { break; }
  }
  for(unsigned i = 0; i < started; i++) {
    while(!atomic_load(&w[i].ready)) { __asm__ volatile("pause"); }
  }
  int ok = tls_value == 42 && tls_zero[70] == 0 && uselocale(NULL) == LC_GLOBAL_LOCALE && started == 2 && w[0].error_address != w[1].error_address &&
           w[0].error_address != &errno && w[1].error_address != &errno &&
           setenv("THREAD_TEST", "after", 1) == 0;
  funlockfile(stream);
  atomic_store(&release_workers, 1);
  for(unsigned i = 0; i < started; i++) {
    void* value;
    if(pthread_join(workers[i], &value) || value != &w[i]) { ok = 0; }
  }
  rewind(stream);
  unsigned lines[2] = {0};
  char line[32];
  while(fgets(line, sizeof(line), stream)) {
    if((line[0] != 'A' && line[0] != 'B') || strcmp(line + 1, " record\n")) { ok = 0; break; }
    lines[line[0] - 'A']++;
  }
  fclose(stream);
  unlink(path);
  unsetenv("THREAD_TEST");
  return ok && lines[0] == RECORDS && lines[1] == RECORDS && atomic_load(&records) == 2 * RECORDS &&
         cancelled_read_releases_stream() && c11_threads();
}
