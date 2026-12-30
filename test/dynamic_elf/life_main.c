#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>
static char logbuf[80];
static size_t length;
void record(char c) { if(length < sizeof(logbuf)-1) { logbuf[length++] = c; } }
void publish(void) { printf("DYNAMIC_TRACE %s\n",logbuf); }
static void pre(void) { record(getenv("PATH") ? 'P' : '!'); }
__attribute__((used, section(".preinit_array"))) static void (*preinit)(void) = pre;
__attribute__((constructor)) static void initialize(void) { record('I'); }
__attribute__((destructor)) static void finalize(void) { record('i'); }
static void at_exit(void) { record('A'); }
static void* worker(void* arg) { (void)arg; record('W'); pthread_exit(NULL); }
int main(int argc, char** argv, char** envp) {
  if(argc != 2 || atexit(at_exit)) { return 55; }
  record('M');
  if(!strcmp(argv[1],"exit")) { exit(38); }
  if(!strcmp(argv[1],"quick")) {
    write(1,"DYNAMIC_IMMEDIATE\n",18);
    _exit(39);
  }
  if(!strcmp(argv[1],"thread")) {
    pthread_t t;
    if(pthread_create(&t,NULL,worker,NULL) || pthread_join(t,NULL)) { return 56; }
  }
  if(!strcmp(argv[1],"fork")) {
    pid_t pid = fork();
    if(pid == 0) { record('C'); return 40; }
    int status;
    if(pid < 0 || waitpid(pid,&status,0)!=pid || !WIFEXITED(status) || WEXITSTATUS(status)!=40) { return 57; }
    record('F');
  }
  if(!strcmp(argv[1],"exec")) {
    char* next[] = {argv[0],"return",NULL};
    execve(next[0],next,envp);
    return 58;
  }
  return 37;
}
