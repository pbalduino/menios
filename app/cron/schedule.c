#include "schedule.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static bool number(const char** p,int max,int* v) {
  if(!isdigit((unsigned char)**p)) { return false; }
  unsigned n=0;
  while(isdigit((unsigned char)**p)) {
    n=n*10u+(unsigned)(*(*p)++-'0');
    if(n>(unsigned)max) { return false; }
  }
  *v=(int)n; return true;
}
static bool field(const char* p,int low,int high,uint64_t* mask) {
  for(;;) {
    int a=low,b=high,step=1;
    if(*p=='*') { ++p; }
    else {
      if(!number(&p,high,&a) || a<low) { return false; }
      b=a;
      if(*p=='-') {
        ++p;
        if(!number(&p,high,&b) || b<a) { return false; }
      }
    }
    if(*p=='/') {
      ++p;
      if(!number(&p,high+1,&step) || !step) { return false; }
    }
    for(int i=a;i<=b;i+=step) { *mask |= UINT64_C(1)<<i; }
    if(*p!=',') { return !*p; }
    ++p;
  }
}
static char* token(char** cursor) {
  char* p=*cursor;
  while(*p==' ' || *p=='\t') { ++p; }
  char* start=p;
  while(*p && *p!=' ' && *p!='\t') { ++p; }
  if(*p) { *p++=0; }
  *cursor=p; return start;
}
bool cron_parse(char* line,bool system,struct schedule* s,char** cmd) {
  memset(s,0,sizeof(*s));
  line[strcspn(line,"\r\n")]=0;
  char* word=token(&line);
  if(!*word || *word=='#') { *cmd=NULL; return true; }
  const char* alias=NULL;
  if(*word=='@') {
    if(!strcmp(word,"@reboot")) { s->reboot=true; }
    else if(!strcmp(word,"@hourly")) { alias="0 * * * *"; }
    else if(!strcmp(word,"@daily") || !strcmp(word,"@midnight")) { alias="0 0 * * *"; }
    else if(!strcmp(word,"@weekly")) { alias="0 0 * * 0"; }
    else if(!strcmp(word,"@monthly")) { alias="0 0 1 * *"; }
    else if(!strcmp(word,"@yearly") || !strcmp(word,"@annually")) { alias="0 0 1 1 *"; }
    else { return false; }
  }
  char short_form[32];
  char* fields=line;
  if(alias) { strcpy(short_form,alias); fields=short_form; word=token(&fields); }
  if(!s->reboot) {
    static const int low[]={0,0,1,1,0},high[]={59,23,31,12,7};
    for(unsigned i=0;i<5;++i) {
      if(i) { word=token(&fields); }
      if(!field(word,low[i],high[i],&s->fields[i])) { return false; }
      if(i==2) { s->any_day=*word=='*'; }
      if(i==4) { s->any_weekday=*word=='*'; }
    }
    if(!alias) { line=fields; }
  }
  if(system && strcmp(token(&line),"root")) { return false; }
  while(*line==' ' || *line=='\t') { ++line; }
  *cmd=line; return *line!=0;
}
bool cron_due(const struct schedule* s,const struct tm* t) {
  if(s->reboot || !(s->fields[0]>>t->tm_min&1) || !(s->fields[1]>>t->tm_hour&1) ||
     !(s->fields[3]>>(t->tm_mon+1)&1)) { return false; }
  bool day=s->fields[2]>>t->tm_mday&1;
  bool weekday=(s->fields[4]>>t->tm_wday&1) || (!t->tm_wday && (s->fields[4]>>7&1));
  return s->any_day || s->any_weekday ? day && weekday : day || weekday;
}
