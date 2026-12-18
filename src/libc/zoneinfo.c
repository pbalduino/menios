#include "zoneinfo.h"
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// Cache the current transition interval. Each thread owns its offset and name.
static _Thread_local struct {
  char zone[128], configured[128];
  bool loaded;
  ino_t config_inode;
  time_t config_mtime;
  time_t start, end;
  struct zone_offset offset;
} cache;

void zone_reset(void) { memset(&cache,0,sizeof(cache)); }

static uint32_t be32(const unsigned char* p) {
  return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static int64_t transition(const unsigned char* p,unsigned width) {
  if(width==4) { return (int32_t)be32(p); }
  return (int64_t)((uint64_t)be32(p)<<32 | be32(p+4));
}

struct table { uint32_t times,types,chars; size_t bytes; };
static bool header(const unsigned char* data,size_t size,unsigned width,struct table* t) {
  if(size<44 || memcmp(data,"TZif",4)) { return false; }
  t->times=be32(data+32); t->types=be32(data+36); t->chars=be32(data+40);
  uint64_t bytes=(uint64_t)t->times*(width+1)+(uint64_t)t->types*6+t->chars+
                 (uint64_t)be32(data+28)*(width+4)+be32(data+24)+be32(data+20);
  if(!t->types || t->types>256 || !t->chars || bytes>size-44) { return false; }
  t->bytes=(size_t)bytes+44;
  return true;
}

// POSIX Mmonth.week.weekday rules, including southern-hemisphere seasons.
static bool abbreviation(const char** cursor,char name[32]) {
  const char* p=*cursor; size_t n=0;
  if(*p=='<') { ++p; while(*p && *p!='>' && n<31) { name[n++]=*p++; } if(*p++!='>') { return false; } }
  else { while(isalpha((unsigned char)*p) && n<31) { name[n++]=*p++; } }
  name[n]=0; *cursor=p; return n>=3;
}
static bool digits(const char** ptr,unsigned max,int* value) {
  const char* p=*ptr; unsigned n=0;
  if(!isdigit((unsigned char)*p)) { return false; }
  while(isdigit((unsigned char)*p)) {
    n=10*n+(unsigned)(*p++-'0');
    if(n>max) { return false; }
  }
  *ptr=p; *value=(int)n; return true;
}
static bool hms(const char** p,int* seconds) {
  int sign=1,h,m=0,s=0;
  if(**p=='-' || **p=='+') { if(*(*p)++=='-') { sign=-1; } }
  if(!digits(p,167,&h)) { return false; }
  if(**p==':') { ++*p; if(!digits(p,59,&m)) { return false; } }
  if(**p==':') { ++*p; if(!digits(p,59,&s)) { return false; } }
  *seconds=sign*(h*3600+m*60+s); return true;
}
static bool boundary(const char** p,int year,time_t* result) {
  int month,week,wday,seconds=7200;
  struct tm begin={.tm_year=year,.tm_mday=1};
  time_t selected;
  if(**p=='M') {
    ++*p;
    if(!digits(p,12,&month) || !month || *(*p)++!='.' ||
       !digits(p,5,&week) || !week || *(*p)++!='.' || !digits(p,6,&wday)) { return false; }
    begin.tm_mon=month-1;
    time_t start=timegm(&begin);
    int day=(wday-begin.tm_wday+7)%7+7*(week-1);
    selected=start+86400L*day;
    struct tm test;
    if(!gmtime_r(&selected,&test)) { return false; }
    if(test.tm_mon!=month-1) { selected-=7*86400L; }
  } else {
    bool julian=**p=='J';
    if(julian) { ++*p; }
    int day;
    if(!digits(p,365,&day) || (julian && day==0)) { return false; }
    if(julian) {
      --day;
      int y=year+1900;
      if(day>=59 && y%4==0 && (y%100!=0 || y%400==0)) { ++day; }
    }
    selected=timegm(&begin)+86400L*day;
  }
  if(**p=='/') { ++*p; if(!hms(p,&seconds)) { return false; } }
  *result=selected+seconds;
  return true;
}
static bool posix_zone(const char* p,time_t epoch,struct zone_offset* out) {
  struct zone_offset standard={0},summer={.daylight=1};
  if(!abbreviation(&p,standard.name) || !hms(&p,&standard.seconds)) { return false; }
  standard.seconds=-standard.seconds;
  if(!*p) { *out=standard; return true; }
  if(!abbreviation(&p,summer.name)) { return false; }
  summer.seconds=standard.seconds+3600;
  if(*p!=',') { if(!hms(&p,&summer.seconds)) { return false; } summer.seconds=-summer.seconds; }
  struct tm utc;
  time_t local=epoch;
  if(__builtin_add_overflow(epoch,(time_t)standard.seconds,&local) || !gmtime_r(&local,&utc)) { return false; }
  time_t start,end;
  if(*p++!=',' || !boundary(&p,utc.tm_year,&start) || *p++!=',' || !boundary(&p,utc.tm_year,&end) || *p) { return false; }
  start-=standard.seconds; end-=summer.seconds;
  bool dst=start<end ? epoch>=start && epoch<end : epoch>=start || epoch<end;
  *out=dst ? summer : standard;
  return true;
}
static bool lookup_file(const unsigned char* data,size_t size,time_t epoch,struct zone_offset* result) {
  struct table t;
  unsigned width=4;
  if(!header(data,size,width,&t)) { return false; }
  if(data[4]=='2' || data[4]=='3' || data[4]=='4') {
    size-=t.bytes; data+=t.bytes; width=8;
    if(!header(data,size,width,&t)) { return false; }
  } else if(data[4]) { return false; }
  const unsigned char* times=data+44;
  unsigned lo=0,hi=t.times;
  while(lo<hi) {
    unsigned mid=lo+(hi-lo)/2;
    if(transition(times+mid*width,width)<=epoch) { lo=mid+1; } else { hi=mid; }
  }
  if(width==8 && lo==t.times && size>t.bytes+2 && data[t.bytes]=='\n') {
    size_t n=size-t.bytes-2;
    char footer[128];
    if(n<sizeof(footer) && data[size-1]=='\n') {
      memcpy(footer,data+t.bytes+1,n); footer[n]=0;
      if(posix_zone(footer,epoch,result)) { cache.start=epoch; cache.end=epoch; return true; }
    }
  }
  const unsigned char* indices=times+t.times*width;
  unsigned type=lo ? indices[lo-1] : 0;
  if(type>=t.types) { return false; }
  const unsigned char* types=indices+t.times;
  const unsigned char* tt=types+6*type;
  if(tt[5]>=t.chars || tt[4]>1) { return false; }
  const char* name=(const char*)(types+6*t.types+tt[5]);
  size_t n=strnlen(name,t.chars-tt[5]);
  if(n>=sizeof(result->name) || n==t.chars-tt[5]) { return false; }
  result->seconds=(int32_t)be32(tt);
  result->daylight=tt[4]; memcpy(result->name,name,n+1);
  cache.start=lo ? transition(times+(lo-1)*width,width) : LLONG_MIN;
  cache.end=lo<t.times ? transition(times+lo*width,width) : LLONG_MAX;
  return true;
}
bool zone_lookup(time_t epoch,struct zone_offset* result) {
  const char* zone=getenv("TZ");
  if(!zone) {
    struct stat st;
    bool exists=stat("/etc/timezone",&st)==0;
    if(!exists) { return false; }
    if(!cache.loaded || st.st_ino!=cache.config_inode || st.st_mtime!=cache.config_mtime) {
      cache.configured[0]=0;
      cache.config_inode=st.st_ino;
      cache.config_mtime=st.st_mtime;
      FILE* f=fopen("/etc/timezone","r");
      if(f) {
        if(fgets(cache.configured,sizeof(cache.configured),f)) {
          cache.configured[strcspn(cache.configured,"\r\n")]=0;
        }
        fclose(f);
      }
      cache.loaded=true;
    }
    zone=cache.configured;
  }
  if(!*zone || !strcmp(zone,"UTC") || !strcmp(zone,"GMT")) { return false; }
  if(*zone==':') { ++zone; }
  if(!strncmp(zone,"UTC+",4) || !strncmp(zone,"UTC-",4)) { return false; } // meniOS fixed-offset syntax
  if(!strcmp(cache.zone,zone) && epoch>=cache.start && epoch<cache.end) { *result=cache.offset; return true; }
  if(posix_zone(zone,epoch,result)) { return true; }
  if(!*zone || *zone=='/' || strstr(zone,"..") || strlen(zone)>=sizeof(cache.zone)) { return false; }
  char path[160];
  snprintf(path,sizeof(path),"/usr/share/zoneinfo/%s",zone);
  FILE* f=fopen(path,"rb");
  if(!f) { return false; }
  bool ok=false;
  if(!fseek(f,0,SEEK_END)) {
    long n=ftell(f);
    if(n>=44 && n<=1<<20 && !fseek(f,0,SEEK_SET)) {
      unsigned char* bytes=malloc((size_t)n);
      if(bytes) { ok=fread(bytes,1,(size_t)n,f)==(size_t)n && lookup_file(bytes,n,epoch,result); free(bytes); }
    }
  }
  fclose(f);
  if(ok) { strcpy(cache.zone,zone); cache.offset=*result; }
  return ok;
}
