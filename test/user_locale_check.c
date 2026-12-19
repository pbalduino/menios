#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <monetary.h>
#include <nl_types.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#define CHECK(expr) do { if(!(expr)) { printf("LOCALE_FAIL line %d %s\n",__LINE__,#expr); return 1; } } while(0)

static void *worker(void *arg) {
  locale_t loc=arg;
  char out[48];
  if(uselocale(loc)!=LC_GLOBAL_LOCALE ||
     snprintf(out,sizeof(out),"%.2f",12.5)!=5 || strcmp(out,"12.50") ||
     uselocale(LC_GLOBAL_LOCALE)!=loc) return NULL;
  return arg;
}

int main(void) {
  char out[160], saved[160], a[128], b[128];
  CHECK(!strcmp(setlocale(LC_ALL,NULL),"C"));
  CHECK(!setenv("LANG","pt_BR.UTF-8",1) && !setenv("LC_TIME","es_ES",1));
  CHECK(!unsetenv("LC_ALL") && setlocale(LC_ALL,""));
  CHECK(!strcmp(setlocale(LC_NUMERIC,NULL),"pt_BR.UTF-8"));
  CHECK(!strcmp(nl_langinfo(MON_3),"marzo"));
  strcpy(saved,setlocale(LC_ALL,NULL));
  CHECK(!setenv("LC_ALL","en_US.utf8",1) && setlocale(LC_ALL,""));
  CHECK(!strcmp(nl_langinfo(MON_3),"March"));
  CHECK(setlocale(LC_ALL,saved) && !strcmp(nl_langinfo(MON_3),"marzo"));
  CHECK(!setlocale(LC_ALL,"xx_XX") && !strcmp(saved,setlocale(LC_ALL,NULL)));
  CHECK(!setenv("LC_ALL","",1) && !setenv("LC_TIME","invalid",1));
  CHECK(!setlocale(LC_ALL,"") && !strcmp(saved,setlocale(LC_ALL,NULL)));
  CHECK(setlocale(LC_ALL,"pt_BR"));
  CHECK(!strcmp(strerror(EACCES),"Permissão negada"));
  CHECK(!strcmp(nl_langinfo(CODESET),"UTF-8") && !strcmp(localeconv()->currency_symbol,"R$"));
  CHECK(snprintf(out,sizeof(out),"%'d/%'.2f",1234567,1234.5)>0 && !strcmp(out,"1.234.567/1.234,50"));
  CHECK(snprintf(out,4,"%.2f",12.5)==5 && !strcmp(out,"12,"));
  char *end;
  CHECK(strtod("12,50x",&end)==12.5 && *end=='x');
  wchar_t wide[32];
  CHECK(swprintf(wide,32,L"%.2f",12.5)==5 && !wcscmp(wide,L"12,50"));
  double scanned=0;
  CHECK(swscanf(wide,L"%lf",&scanned)==1 && scanned==12.5);
  CHECK(setlocale(LC_NUMERIC,"C"));
  CHECK(strfmon(out,sizeof(out),"%n",-1234.5)>0 && !strcmp(out,"-R$ 1.234,50"));
  CHECK(strfmon(out,2,"%n",10.0)==-1 && errno==E2BIG);
  locale_t es=newlocale(LC_ALL_MASK,"es_ES",NULL);
  CHECK(es && strfmon_l(out,sizeof(out),es,"%i",19.5)>0 && !strcmp(out,"19,50 EUR"));
  CHECK(strcoll_l("nz","ñ",es)<0 && strcoll_l("ñ","o",es)<0);
  CHECK(strcoll_l("ñ","n\xcc\x83",es)==0);
  CHECK(strxfrm_l(a,"nz",sizeof(a),es)<sizeof(a) && strxfrm_l(b,"ñ",sizeof(b),es)<sizeof(b));
  CHECK(strcmp(a,b)<0 && strxfrm_l(NULL,"ñ",0,es)==strlen(b));
  CHECK(strcoll("ñ","nz")<0);
  const time_t epoch=0;
  struct tm tm;
  CHECK(!setenv("TZ","America/Sao_Paulo",1));
  tzset();
  CHECK(localtime_r(&epoch,&tm));
  CHECK(strftime_l(out,sizeof(out),"%A %d %B %Y %H:%M %z",&tm,es)>0 &&
        !strcmp(out,"miércoles 31 diciembre 1969 21:00 -0300"));
  CHECK(strftime(out,sizeof(out),"%A %x %X",&tm)>0 && !strcmp(out,"quarta-feira 31/12/1969 21:00:00"));
  CHECK(!setenv("NLSPATH","/nonexistent/%N:/usr/share/locale/%L/LC_MESSAGES/%N.cat",1));
  nl_catd cat=catopen("menios",NL_CAT_LOCALE);
  CHECK(cat!=(nl_catd)-1 && !strcmp(catgets(cat,1,1,"missing"),"uso: date [-u] [+FORMATO]"));
  CHECK(!strcmp(catgets(cat,1,999,"fallback"),"fallback") && !catclose(cat));
  CHECK(catopen("/missing.cat",0)==(nl_catd)-1);
  FILE *bad=fopen("/tmp/locale-invalid.cat","w");
  CHECK(bad && fputs("malformed",bad)>=0 && !fclose(bad));
  CHECK(catopen("/tmp/locale-invalid.cat",0)==(nl_catd)-1 && errno==EBADMSG);
  CHECK(!unlink("/tmp/locale-invalid.cat"));
  locale_t us=duplocale(es);
  CHECK(us && newlocale(LC_NUMERIC_MASK,"en_US",us)==us);
  CHECK(setlocale(LC_NUMERIC,"pt_BR"));
  pthread_t thread;
  void *result=NULL;
  CHECK(!pthread_create(&thread,NULL,worker,us) && !pthread_join(thread,&result) && result==us);
  CHECK(!strcmp(nl_langinfo(RADIXCHAR),","));
  freelocale(us);
  freelocale(es);
  CHECK(setlocale(LC_ALL,"POSIX") && !strcmp(setlocale(LC_ALL,NULL),"C"));
  puts("LOCALE_OK");
  return 0;
}
