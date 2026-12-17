#include <stdio.h>
#include <sys/mount.h>

int main(int argc, char** argv) {
  if(argc != 2) { fprintf(stderr, "usage: umount TARGET\n"); return 2; }
  if(umount(argv[1])) { perror("umount"); return 1; }
  return 0;
}
