#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char** argv) {
  int rc;
  if(argc == 4 && strcmp(argv[1], "-s") == 0) {
    rc = symlink(argv[2], argv[3]);
  } else if(argc == 3) {
    rc = link(argv[1], argv[2]);
  } else {
    fprintf(stderr, "usage: ln [-s] TARGET LINK\n");
    return 2;
  }
  if(rc) { perror("ln"); return 1; }
  return 0;
}
