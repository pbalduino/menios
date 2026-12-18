#include <stdio.h>
#include <string.h>
#include <time.h>

int main(int argc,char** argv) {
  int pretty=0,since=0;
  if(argc==2) {
    pretty=!strcmp(argv[1],"-p") || !strcmp(argv[1],"--pretty");
    since=!strcmp(argv[1],"-s") || !strcmp(argv[1],"--since");
    if(!strcmp(argv[1],"--help")) { puts("usage: uptime [-p|--pretty|-s|--since]"); return 0; }
  }
  if(argc>2 || (argc==2 && !pretty && !since)) { return 1; }
  struct timespec mono;
  if(clock_gettime(CLOCK_MONOTONIC,&mono)) { perror("uptime"); return 1; }
  long days=mono.tv_sec/86400, hours=mono.tv_sec/3600%24, mins=mono.tv_sec/60%60;
  if(pretty) {
    printf("up %ld day%s, %ld hour%s, %ld minute%s\n",days,days==1?"":"s",hours,hours==1?"":"s",mins,mins==1?"":"s");
    return 0;
  }
  time_t now=time(NULL);
  if(since) { now-=mono.tv_sec; }
  struct tm* t=localtime(&now);
  if(!t) { return 1; }
  if(since) { printf("%04d-%02d-%02d ",t->tm_year+1900,t->tm_mon+1,t->tm_mday); }
  printf("%02d:%02d:%02d",t->tm_hour,t->tm_min,t->tm_sec);
  if(since) { putchar('\n'); return 0; }
  FILE* load=fopen("/proc/loadavg","r");
  char averages[64];
  if(!load || !fgets(averages,sizeof(averages),load)) { perror("uptime: loadavg"); return 1; }
  fclose(load);
  // Init currently launches a console without any authenticated login sessions.
  printf(" up %ld days, %02ld:%02ld, 0 users, load average: %s",days,hours,mins,averages);
  return 0;
}
