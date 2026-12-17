#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char** argv) {
  if(argc != 2) { fprintf(stderr,"usage: readlink PATH\n"); return 2; }
  char target[256];
  ssize_t n = readlink(argv[1],target,sizeof(target));
  if(n < 0) { perror("readlink"); return 1; }
  fwrite(target,1,n,stdout);
  putchar('\n');
  return 0;
}
