#include <stdio.h>
#include <string.h>
#include <sys/mount.h>

int main(int argc, char** argv) {
  if(argc == 1) {
    FILE* f = fopen("/proc/mounts", "r");
    if(!f) { perror("/proc/mounts"); return 1; }
    char line[512];
    while(fgets(line, sizeof(line), f)) { fputs(line, stdout); }
    fclose(f);
    return 0;
  }
  unsigned long flags = 0;
  int i = 1;
  while(i < argc && (!strcmp(argv[i], "-r") || !strcmp(argv[i], "--noexec"))) {
    flags |= !strcmp(argv[i++], "-r") ? MS_RDONLY : MS_NOEXEC;
  }
  if(argc - i != 4 || strcmp(argv[i], "-t")) {
    fprintf(stderr, "usage: mount [-r] [--noexec] -t TYPE SOURCE TARGET\n"); return 2;
  }
  if(mount(argv[i+2], argv[i+3], argv[i+1], flags, NULL)) { perror("mount"); return 1; }
  return 0;
}
