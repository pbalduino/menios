#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern int archive_value(void);
extern char** environ;
static _Thread_local int tls_value = 17;
static FILE* log_file;
static const char* mode;
static void mark(char c) { if(write(1, &c, 1) != 1) { _exit(100); } }

static void preinit(void) {
  if(tls_value != 17 || !getenv("LIFECYCLE")) { _exit(101); }
  tls_value = 23;
  mark('P');
}
__attribute__((used,section(".preinit_array"))) static void (*const pre)(void) = preinit;

static void from_ctor(void) { mark('H'); }
__attribute__((constructor(200))) static void second(void) {
  char* memory = malloc(64);
  const char* value = getenv("LIFECYCLE");
  if(!memory || !value || strcmp(value, "ready") || tls_value != 23) { _exit(102); }
  errno = EDOM;
  strcpy(memory, value);
  if(errno != EDOM || strcmp(memory, "ready") || !pthread_self()) { _exit(103); }
  free(memory);
  if(atexit(from_ctor) || setvbuf(stdout, NULL, _IOFBF, 1024) || fputs("S", stdout) == EOF) { _exit(104); }
  mark('B');
}
__attribute__((constructor)) static void third(void) { mark('C'); }
__attribute__((destructor)) static void first_dtor(void) {
  if(!getenv("LIFECYCLE") || tls_value != 23 || atexit(from_ctor) == 0 || errno != EBUSY) { _exit(105); }
  if(fputs("d", log_file) == EOF || fputs("D", stdout) == EOF) { _exit(106); }
  mark('c');
}
__attribute__((destructor(200))) static void second_dtor(void) { mark('b'); }

static void* worker(void* arg) {
  if(tls_value != 17) { _exit(107); }
  tls_value = 99;
  if(arg) { exit(91); }
  return NULL;
}
static void extra(void) { mark('R'); }
static void first_handler(void) { mark('X'); }
static void last_handler(void) {
  mark('Y');
  if(!strcmp(mode, "recursive")) { exit(44); }
  if(!strcmp(mode, "concurrent")) {
    pthread_t tid;
    if(pthread_create(&tid, NULL, worker, (void*)1) || pthread_join(tid, NULL)) { _exit(108); }
  }
  if(atexit(extra) || fputs("h", log_file) == EOF) { _exit(109); }
}

int main(int argc, char** argv, char** envp) {
  if(argc != 2 || envp != environ || archive_value() != 101) { return 110; }
  mark('M');
  mode = argv[1];
  log_file = fopen("/tmp/elf-exit-output", "w");
  if(!log_file || atexit(first_handler) || atexit(last_handler)) { _exit(111); }
  pthread_t tid;
  if(pthread_create(&tid, NULL, worker, NULL) || pthread_join(tid, NULL) || tls_value != 23) { _exit(112); }
  if(!strcmp(mode, "immediate")) { _exit(41); }
  if(!strcmp(mode, "last-thread")) { pthread_exit(NULL); }
  if(!strcmp(mode, "exec")) {
    char* args[] = {argv[0], "return", NULL};
    execve(argv[0], args, envp);
    _exit(113);
  }
  if(!strcmp(mode, "fork")) {
    pid_t child = fork();
    if(!child) { mark('F'); _exit(tls_value); }
    int status;
    if(child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 23) {
      _exit(114);
    }
  }
  if(!strcmp(mode, "exit")) { exit(38); }
  return 37;
}
