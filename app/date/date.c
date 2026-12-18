#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
int main(int argc,char** argv) {
  time_t now=time(NULL); struct tm tm;
  int utc=argc>1 && !strcmp(argv[1],"-u");
  const char* format="%Y-%m-%d %H:%M:%S";
  if(argc>1+utc) {
    if(argc!=2+utc || argv[1+utc][0]!='+') { fputs("usage: date [-u] [+FORMAT]\n",stderr); return 1; }
    format=argv[1+utc]+1;
  }
  if(utc) { setenv("TZ","UTC",1); tzset(); }
  if(!(utc ? gmtime_r(&now,&tm) : localtime_r(&now,&tm))) { return 1; }
  char output[512];
  if(!strftime(output,sizeof(output),format,&tm) && *format) { return 1; }
  puts(output); return 0;
}
