#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
int main(int argc,char** argv) {
  if(argc==1) {
    char* args[]={"cat","/usr/share/zoneinfo/zone.tab",NULL};
    execv("/bin/cat",args); perror("tzselect"); return 1;
  }
  if(argc!=2 || argv[1][0]=='/' || strstr(argv[1],"..") || strlen(argv[1])>120) { return 1; }
  char path[160],magic[4];
  snprintf(path,sizeof(path),"/usr/share/zoneinfo/%s",argv[1]);
  FILE* f=fopen(path,"rb");
  int valid=f && fread(magic,1,4,f)==4 && !memcmp(magic,"TZif",4);
  if(f) { fclose(f); }
  if(!valid) { fputs("tzselect: unknown zone\n",stderr); return 1; }
  char tmp[]="/etc/.tzXXXXXX";
  int fd=mkstemp(tmp);
  if(fd<0) { perror("tzselect"); return 1; }
  int rc=dprintf(fd,"%s\n",argv[1])<0;
  if(close(fd) || rc || rename(tmp,"/etc/timezone")) { unlink(tmp); perror("tzselect"); return 1; }
  return 0;
}
