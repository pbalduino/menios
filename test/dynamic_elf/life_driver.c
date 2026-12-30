#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>
int main(int argc, char** argv, char** envp) {
  (void)argc; (void)argv;
  const char* modes[] = {"return","exit","quick","thread","fork","exec"};
  const int expected[] = {37,38,39,37,37,37};
  for(unsigned i=0;i<6;++i) {
    pid_t pid = fork();
    if(pid == 0) {
      char* next[] = {"/bin/ld_life",(char*)modes[i],NULL};
      execve(next[0],next,envp);
      _exit(99);
    }
    int status;
    if(pid<0 || waitpid(pid,&status,0)!=pid || !WIFEXITED(status) || WEXITSTATUS(status)!=expected[i]) {
      printf("DYNAMIC_STATUS_FAIL %s %d\n", modes[i], status);
      return 1;
    }
  }
  puts("DYNAMIC_STATUS_OK");
  return 0;
}
