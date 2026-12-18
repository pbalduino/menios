#include "../cron/schedule.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void run_table(const char* path,bool system,bool startup,const struct tm* local) {
  FILE* f=fopen(path,"r");
  if(!f) { if(errno!=ENOENT) { perror(path); } return; }
  if(fcntl(fileno(f),F_SETFD,FD_CLOEXEC)<0) { perror("crond: table descriptor"); fclose(f); return; }
  char line[512]; unsigned row=0;
  while(fgets(line,sizeof(line),f)) {
    ++row;
    if(!strchr(line,'\n') && !feof(f)) {
      int ch; do { ch=fgetc(f); } while(ch!='\n' && ch!=EOF);
      dprintf(2,"crond: %s:%u line too long\n",path,row); continue;
    }
    char* command=NULL; struct schedule s;
    if(!cron_parse(line,system,&s,&command)) { dprintf(2,"crond: %s:%u invalid entry\n",path,row); continue; }
    if(!command || !(s.reboot ? startup : cron_due(&s,local))) { continue; }
    pid_t pid=fork();
    if(pid==0) {
      int input=open("/dev/null",O_RDONLY);
      if(chdir("/") || input<0 || dup2(input,0)<0) { _exit(126); }
      if(input) { close(input); }
      char* args[]={"mosh","-c",command,NULL};
      char* env[]={"PATH=/bin:/usr/bin:/sbin:/usr/sbin","HOME=/root","PWD=/",NULL};
      execve("/bin/mosh",args,env);
      _exit(127);
    }
    if(pid<0) { perror("crond: fork"); }
    else { dprintf(2,"crond: %s:%u started pid %d\n",path,row,(int)pid); }
  }
  fclose(f);
}

int main(int argc,char** argv) {
  if(argc>2 || (argc==2 && strcmp(argv[1],"-n") && strcmp(argv[1],"--once"))) {
    fputs("usage: crond [-n|--once]\n",stderr); return 1;
  }
  bool once=argc==2 && !strcmp(argv[1],"--once"),first=true;
  time_t last=-1;
  for(;;) {
    time_t now=time(NULL);
    struct tm local;
    if(now!=(time_t)-1 && now/60>last && localtime_r(&now,&local)) {
      if(!first && now/60>last+1) { dprintf(2,"crond: skipped %ld missed minutes\n",(long)(now/60-last-1)); }
      last=now/60;
      run_table("/etc/crontab",true,first,&local);
      run_table("/var/spool/cron/crontabs/root",false,first,&local);
      first=false;
    }
    int status;
    pid_t pid;
    while((pid=waitpid(-1,&status,once ? 0 : WNOHANG))>0) {
      if(status) { dprintf(2,"crond: pid %d returned wait status %d\n",(int)pid,status); }
    }
    if(once) { return first; }
    sleep(1);
  }
}
