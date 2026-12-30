#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>

int main(int argc, char** argv, char** envp) {
  (void)argc; (void)argv;
  const char* paths[] = {"/bin/bad_interp", "/bin/no_library", "/bin/no_symbol"};
  for(size_t i=0; i<3; ++i) {
    pid_t pid = fork();
    if(pid == 0) {
      char* args[] = {(char*)paths[i], NULL};
      execve(paths[i], args, envp);
      // A failed kernel exec must return to this image. Once the interpreter
      // has started, a missing dependency or symbol exits the new process.
      _exit(errno == ENOEXEC ? 8 : 99);
    }
    int status;
    if(pid < 0 || waitpid(pid,&status,0) != pid || !WIFEXITED(status) ||
       WEXITSTATUS(status) != (i == 0 ? 8 : 127)) { return 1; }
  }
  puts("ELF_FAILURES_OK");
  return 0;
}
