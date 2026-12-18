#include "../cron/schedule.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char table[]="/var/spool/cron/crontabs/root";

static int copy(FILE* in,FILE* out,bool validate) {
  char line[512],parsed[512]; unsigned n=0;
  while(fgets(line,sizeof(line),in)) {
    ++n;
    if(validate) {
      struct schedule s; char* command;
      strcpy(parsed,line);
      if((!strchr(line,'\n') && !feof(in)) || !cron_parse(parsed,false,&s,&command)) {
        fprintf(stderr,"crontab: invalid entry on line %u\n",n); return 1;
      }
    }
    if(fputs(line,out)==EOF) { return 1; }
  }
  return ferror(in) || fflush(out);
}
int main(int argc,char** argv) {
  if(argc!=2) { fputs("usage: crontab -e|-l|-r|FILE|-\n",stderr); return 1; }
  if(!strcmp(argv[1],"-r")) { if(unlink(table)) { perror(table); return 1; } return 0; }
  bool edit=!strcmp(argv[1],"-e"),list=!strcmp(argv[1],"-l");
  FILE* in=!strcmp(argv[1],"-") ? stdin : fopen(edit || list ? table : argv[1],"r");
  if(!in && !(edit && errno==ENOENT)) { perror("crontab"); return 1; }
  if(list) { int rc=copy(in,stdout,false); fclose(in); return rc; }
  char tmp[]="/var/spool/cron/crontabs/.tabXXXXXX";
  int fd=mkstemp(tmp);
  if(fd<0) { perror("crontab"); return 1; }
  FILE* out=fdopen(fd,"w");
  int rc=!out || (in && copy(in,out,!edit));
  if(out) { if(fclose(out)) { rc=1; } } else { close(fd); }
  if(in && in!=stdin) { fclose(in); }
  if(!rc && edit) {
    pid_t pid=fork();
    if(pid==0) { char* args[]={"moe",tmp,NULL}; execv("/bin/moe",args); _exit(127); }
    int status;
    if(pid<0 || waitpid(pid,&status,0)!=pid || status) { rc=1; }
    if(!rc) {
      in=fopen(tmp,"r"); out=fopen("/dev/null","w");
      rc=!in || !out || copy(in,out,true);
      if(in) { fclose(in); } if(out) { fclose(out); }
    }
  }
  if(!rc && rename(tmp,table)) { perror("crontab"); rc=1; }
  if(rc) { unlink(tmp); }
  return rc;
}
