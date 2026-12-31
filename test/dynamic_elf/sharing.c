#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int transfer_file(const char* source,const char* dest) {
  int in=open(source,O_RDONLY), out=open(dest,O_CREAT|O_TRUNC|O_WRONLY,0755);
  char buffer[4096];
  if(in<0 || out<0) { return 0; }
  ssize_t n;
  while((n=read(in,buffer,sizeof(buffer)))>0) {
    if(write(out,buffer,n)!=n) { return 0; }
  }
  int ok=n==0 && !fsync(out);
  close(out); close(in); return ok;
}
static int counters(long* frames,long* mappings) {
  char buf[384];
  int fd=open("/proc/meminfo",O_RDONLY);
  if(fd<0) { return 0; }
  ssize_t n=read(fd,buf,sizeof(buf)-1);
  close(fd);
  if(n<=0) { return 0; }
  buf[n]=0;
  const char* f=strstr(buf,"image_shared_frames: ");
  const char* m=strstr(buf,"image_shared_mappings: ");
  if(!f || !m) { return 0; }
  *frames=atol(f+strlen("image_shared_frames: "));
  *mappings=atol(m+strlen("image_shared_mappings: "));
  return 1;
}
static int check_pages(const unsigned char* data,const unsigned char* text,int v) {
  if(!data || !text) { return 0; }
  for(unsigned i=0;i<16;++i) { if(data[4096*i]!=v || ((int(*)(void))(text+4096*i))()!=v) { return 0; } }
  return 1;
}
int main(int argc,char** argv) {
  const char* path="/home/image-pages.so";
  int child=argc==3;
  int replacement=argc==2;
  if(!child && !replacement && !transfer_file("/lib/pages.so",path)) { return 1; }
  char signal='r';
  if(child && (write(atoi(argv[1]),&signal,1)!=1 || read(atoi(argv[2]),&signal,1)!=1)) { return 13; }
  void* h=dlopen(path,RTLD_NOW);
  if(!h) { printf("SHARE %s\n",dlerror()); return 2; }
  unsigned char* data=dlsym(h,"payload");
  unsigned char* text=dlsym(h,"text_pages");
  if(replacement) { return !check_pages(data,text,23); }
  int* var=dlsym(h,"private_value");
  if(!check_pages(data,text,19) || !var || *var) { return 3; }
  *var=child?3:7;
  if(child) {
    signal='x';
    if(write(atoi(argv[1]),&signal,1)!=1 || read(atoi(argv[2]),&signal,1)!=1) { return 4; }
    return *var!=3 || !check_pages(data,text,19);
  }
  int ready[2],done[2];
  if(pipe(ready) || pipe(done)) { return 5; }
  pid_t pid=fork();
  if(!pid) {
    close(ready[0]); close(done[1]);
    char a[16],b[16];
    snprintf(a,sizeof(a),"%d",ready[1]); snprintf(b,sizeof(b),"%d",done[0]);
    char* args[]={argv[0],a,b,NULL};
    execv(argv[0],args); _exit(20);
  }
  close(ready[1]); close(done[0]);
  long base_frames,base_mappings;
  if(pid<0 || read(ready[0],&signal,1)!=1 || !counters(&base_frames,&base_mappings) ||
     write(done[1],&signal,1)!=1) { return 14; }
  if(pid<0 || read(ready[0],&signal,1)!=1 || *var!=7) { return 6; }
  long frames,mappings;
  if(!counters(&frames,&mappings) || (mappings-base_mappings)-(frames-base_frames)<32) { return 7; }
  printf("SHARING_LIVE frames=%ld mappings=%ld saved=%ld\n",frames,mappings,(mappings-base_mappings)-(frames-base_frames));
  if(!transfer_file("/lib/pages-next.so",path) || !check_pages(data,text,19)) { return 8; }
  pid_t next=fork();
  if(next==0) {
    char* args[]={argv[0],"replacement",NULL};
    execv(argv[0],args); _exit(21);
  }
  int next_status;
  if(next<0 || waitpid(next,&next_status,0)!=next || next_status || !check_pages(data,text,19) ||
     write(done[1],&signal,1)!=1) { return 15; }
  int status;
  if(waitpid(pid,&status,0)!=pid || !WIFEXITED(status) || WEXITSTATUS(status)) { return 9; }
  if(!counters(&frames,&mappings) || dlclose(h)) { return 10; }
  long after,unused;
  if(!counters(&after,&unused) || frames-after<32) { return 11; }
  h=dlopen(path,RTLD_NOW);
  if(!h || !check_pages(dlsym(h,"payload"),dlsym(h,"text_pages"),23) || dlclose(h)) { return 12; }
  printf("DYNAMIC_PAGES_OK released=%ld\n",frames-after);
  return 0;
}
