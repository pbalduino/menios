#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MAX_ARGS = 63, MAX_ITEM = 4095 };

// Return 1 for an item, 0 at EOF, and -1 for malformed input.
static int item(char* text) {
  size_t used = 0;
  int quote = 0, started = 0;
  for(;;) {
    int c = getchar();
    if(c == EOF) {
      if(ferror(stdin) || quote) { return -1; }
      text[used] = 0;
      return started;
    }
    if(c == 0) { return -1; }
    if(!quote && isspace(c)) {
      if(!started) { continue; }
      text[used] = 0;
      return 1;
    }
    started = 1;
    if(!quote && (c == '\'' || c == '"')) { quote = c; continue; }
    if(quote && c == quote) { quote = 0; continue; }
    if(!quote && c == '\\') {
      c = getchar();
      if(c == EOF || !c) { return -1; }
    }
    if(used == MAX_ITEM) { return -1; }
    text[used++] = (char)c;
  }
}

static int invoke(char** args) {
  pid_t child = fork();
  if(child < 0) { perror("xargs: fork"); return 1; }
  if(!child) {
    int fd = open("/dev/null",O_RDONLY);
    if(fd < 0 || dup2(fd,0) < 0) { _exit(126); }
    if(fd) { close(fd); }
    execvp(args[0],args);
    int status = errno == ENOENT ? 127 : 126;
    perror(args[0]);
    _exit(status);
  }
  int status;
  pid_t rc;
  do { rc = waitpid(child,&status,0); } while(rc < 0 && errno == EINTR);
  if(rc < 0) { perror("xargs: wait"); return 1; }
  if(!WIFEXITED(status)) { return 125; }
  int code = WEXITSTATUS(status);
  if(code == 255) { return 124; }
  if(code == 126 || code == 127) { return code; }
  return code ? 123 : 0;
}

int main(int argc, char** argv) {
  int i = 1;
  long limit = MAX_ARGS;
  if(i < argc && !strcmp(argv[i],"-n")) {
    if(++i == argc) { return 1; }
    char* end;
    limit = strtol(argv[i++],&end,10);
    if(*end || limit <= 0) { fputs("xargs: -n requires a positive count\n",stderr); return 1; }
  }
  if(i < argc && !strcmp(argv[i],"--")) { ++i; }
  char* args[MAX_ARGS+1];
  int base = 0;
  while(i < argc && base < MAX_ARGS) { args[base++] = argv[i++]; }
  if(!base) { args[base++] = "echo"; }
  if(base == MAX_ARGS) { fputs("xargs: too many initial arguments\n",stderr); return 1; }
  int result = 0, count = base, seen = 0;
  for(;;) {
    char word[MAX_ITEM+1];
    int rc = item(word);
    if(rc < 0) { fputs("xargs: invalid or oversized input item\n",stderr); return 1; }
    if(rc) {
      args[count] = malloc(strlen(word)+1);
      if(!args[count]) { perror("xargs"); return 1; }
      strcpy(args[count++],word);
      seen = 1;
    }
    if(count == MAX_ARGS || count-base == limit || !rc) {
      if(count > base || !seen) {
        args[count] = NULL;
        int code = invoke(args);
        if(code && code != 123) { return code; }
        if(code) { result = code; }
        while(count > base) { free(args[--count]); }
      }
    }
    if(!rc) { return result; }
  }
}
