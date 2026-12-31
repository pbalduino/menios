#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>
extern int check_late_tls(void);
extern int leaf_tls(int,int);
static __thread volatile int main_value = 73;
static char logbuf[80];
static size_t length;
void record(char c) { if(length < sizeof(logbuf)-1) { logbuf[length++] = c; } }
void publish(void) { printf("DYNAMIC_TRACE %s\n",logbuf); }
static void pre(void) { record(getenv("PATH") ? 'P' : '!'); }
__attribute__((used, section(".preinit_array"))) static void (*preinit)(void) = pre;
__attribute__((constructor)) static void initialize(void) { record('I'); }
__attribute__((destructor)) static void finalize(void) { record('i'); }
static void at_exit(void) { record('A'); }
static void* worker(void* arg) {
  (void)arg;
  if(main_value != 73 || !leaf_tls(17,24)) { return (void*)1; }
  main_value = 99;
  errno = ERANGE;
  if(!leaf_tls(24,25) || errno != ERANGE) { return (void*)1; }
  record('W');
  return NULL;
}
int main(int argc, char** argv, char** envp) {
  if(argc != 2 || atexit(at_exit)) { return 55; }
  if(main_value++ != 73 || !leaf_tls(18,20)) { return 54; }
  record('M');
  if(!strcmp(argv[1],"exit")) { exit(38); }
  if(!strcmp(argv[1],"quick")) {
    write(1,"DYNAMIC_IMMEDIATE\n",18);
    _exit(39);
  }
  if(!strcmp(argv[1],"thread")) {
    if(!check_late_tls()) { return 59; }
    pthread_t t;
    void* result;
    errno = EINVAL;
    if(pthread_create(&t,NULL,worker,NULL) || pthread_join(t,&result) || result ||
       errno != EINVAL || main_value != 74 || !leaf_tls(20,21)) { return 56; }
  }
  if(!strcmp(argv[1],"fork")) {
    pid_t pid = fork();
    if(pid == 0) { record(main_value++ == 74 && leaf_tls(20,21) ? 'C' : '!'); return 40; }
    int status;
    if(pid < 0 || waitpid(pid,&status,0)!=pid || !WIFEXITED(status) || WEXITSTATUS(status)!=40) { return 57; }
    record(main_value == 74 && leaf_tls(20,22) ? 'F' : '!');
  }
  if(!strcmp(argv[1],"exec")) {
    char* next[] = {argv[0],"return",NULL};
    execve(next[0],next,envp);
    return 58;
  }
  return 37;
}
