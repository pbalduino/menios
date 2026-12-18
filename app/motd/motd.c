#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(void) {
  char hush[256];
  const char* home = getenv("HOME");
  if(home && snprintf(hush,sizeof(hush),"%s/.hushlogin",home) < (int)sizeof(hush) &&
     access(hush,F_OK) == 0) { return 0; }
  FILE* f = fopen("/etc/motd","r");
  if(!f) { if(errno == ENOENT) { return 0; } perror("motd"); return 1; }
  size_t limit = 65536;
  char* data = malloc(limit+1);
  if(!data) { fclose(f); return 1; }
  size_t n = fread(data,1,limit,f);
  int failed = ferror(f) || fgetc(f) != EOF || ferror(f);
  fclose(f);
  if(failed) { fputs("motd: unreadable or larger than 64 KiB\n",stderr); free(data); return 1; }
  srand((unsigned)time(NULL) ^ (unsigned)getpid());
  size_t begin = 0, chosen = 0, length = 0, messages = 0;
  for(size_t pos = 0; pos <= n;) {
    size_t end = pos;
    while(end < n && data[end] != '\n') { ++end; }
    size_t chars = end-pos;
    if(chars && data[end-1] == '\r') { --chars; }
    if(pos == n || (chars == 3 && !memcmp(data+pos,"---",3))) {
      if(pos > begin && (size_t)rand() % ++messages == 0) { chosen = begin; length = pos-begin; }
      begin = end+1;
    }
    if(pos == n) { break; }
    pos = end < n ? end+1 : n;
  }
  int rc = fwrite(data+chosen,1,length,stdout) != length || fflush(stdout);
  free(data);
  return rc;
}
