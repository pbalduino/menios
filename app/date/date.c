#include <locale.h>
#include <nl_types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(int argc, char **argv) {
  setlocale(LC_ALL,"");
  time_t now=time(NULL);
  struct tm tm;
  int utc=argc>1 && !strcmp(argv[1],"-u");
  const char *format=!strcmp(setlocale(LC_TIME,NULL),"C") ? "%Y-%m-%d %H:%M:%S" : "%c";
  if(argc>1+utc) {
    if(argc!=2+utc || argv[1+utc][0]!='+') {
      nl_catd catalog=catopen("menios",NL_CAT_LOCALE);
      fprintf(stderr,"%s\n",catgets(catalog,1,1,"usage: date [-u] [+FORMAT]"));
      if(catalog!=(nl_catd)-1) catclose(catalog);
      return 1;
    }
    format=argv[1+utc]+1;
  }
  if(utc) { setenv("TZ","UTC",1); tzset(); }
  if(!(utc ? gmtime_r(&now,&tm) : localtime_r(&now,&tm))) return 1;
  char output[512];
  if(!strftime(output,sizeof(output),format,&tm) && *format) return 1;
  puts(output);
  return 0;
}
