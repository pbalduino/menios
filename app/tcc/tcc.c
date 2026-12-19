// meniOS uses GNU ld to place text, data and TLS in the SDK's address windows.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char compiler[]="/usr/lib/tcc/tcc-compiler";

static int run(char** args) {
  pid_t pid=fork();
  if(!pid) { execv(args[0],args); perror(args[0]); _exit(127); }
  if(pid<0) { perror("tcc: fork"); return 1; }
  int status;
  while(waitpid(pid,&status,0)<0) { if(errno!=EINTR) { return 1; } }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int main(int argc,char** argv) {
  for(int i=1;i<argc;++i) {
    if(!strcmp(argv[i],"-c") || !strcmp(argv[i],"-E") || !strcmp(argv[i],"-v") ||
       !strcmp(argv[i],"-h") || !strcmp(argv[i],"-nostdlib")) {
      execv(compiler,argv); perror(compiler); return 1;
    }
  }
  int link_math=0;
  const char* source=NULL;
  char* output="a.out";
  char* compile[64]={(char*)compiler,"-c"}; int n=2;
  for(int i=1;i<argc;++i) {
    if(!strcmp(argv[i],"-o") && i+1<argc) { output=argv[++i]; }
    else if(!strcmp(argv[i],"-lm")) { link_math=1; }
    else if(argv[i][0]=='-' && (argv[i][1]=='I' || argv[i][1]=='D' || argv[i][1]=='O')) {
      if(n>=60) { return 1; } compile[n++]=argv[i];
    } else if(!source && argv[i][0]!='-') { source=argv[i]; }
    else { source=NULL; break; }
  }
  if(!source) { fputs("usage: tcc [-Ipath] [-Dname] source.c [-lm] [-o executable] or tcc -c source.c\n",stderr); return 1; }
  char temp[]="/tmp/tccXXXXXX";
  int fd=mkstemp(temp);
  if(fd<0) { perror("tcc"); return 1; }
  close(fd);
  compile[n++]=(char*)source; compile[n++]="-o"; compile[n++]=temp; compile[n]=NULL;
  int rc=run(compile);
  if(!rc) {
    char* link[]={"/bin/ld","-static","-T","/usr/lib/user_elf.ld","-o",output,
                  "/usr/lib/crt0.o",temp,"--start-group","/usr/lib/libmeniosc.a",
                  "/usr/lib/tcc/libtcc1.a","--end-group",link_math ? "/usr/lib/libm.a" : NULL,NULL};
    rc=run(link);
  }
  unlink(temp);
  return rc;
}
