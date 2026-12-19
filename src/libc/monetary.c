#include "locale_internal.h"
#include <monetary.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

extern int __menios_fp_snprintf(char *, size_t, const char *, ...);
struct money_format {
  int width, left_digits, precision;
  char fill;
  bool left, grouped, symbol, parentheses, align_sign, extended, international;
};

static int digits(const char **fmt) {
  int result=0;
  while(**fmt >= '0' && **fmt <= '9') {
    int d = *(*fmt)++ - '0';
    if(result > (INT_MAX-d)/10) return -1;
    result = result*10+d;
  }
  return result;
}

static bool conversion(const char **format, struct money_format *f) {
  const char *p=*format;
  for(;; ++p) {
    if(*p=='=') { if(!*++p) return false; f->fill=*p; }
    else if(*p=='^') f->grouped=false;
    else if(*p=='!') f->symbol=false;
    else if(*p=='(') f->parentheses=true;
    else if(*p=='-') f->left=true;
    else if(*p!='+') break;
  }
  f->width=digits(&p);
  if(*p=='#') { ++p; f->align_sign=true; f->left_digits=digits(&p); }
  if(*p=='.') { ++p; f->precision=digits(&p); }
  if(f->width<0 || f->left_digits<0 || f->precision<0) return false;
  if(*p=='L') { f->extended=true; ++p; }
  if(*p!='n' && *p!='i') return false;
  f->international=*p=='i';
  *format=p+1;
  return true;
}

static ssize_t amount(char *out, size_t size, long double value, const struct lconv *lc,
                      const struct money_format *f) {
  bool negative=__builtin_signbitl(value);
  if(negative) value=-value;
  if((size_t)f->precision>=size || (size_t)f->width>=size || (size_t)f->left_digits>=size) {
    errno=E2BIG; return -1;
  }
  int bytes=__menios_fp_snprintf(NULL,0,"%.*Lf",f->precision,value);
  if(bytes<0 || (size_t)bytes>=size) { errno=E2BIG; return -1; }
  char *number=malloc((size_t)bytes+1);
  if(!number) return -1;
  if(__menios_fp_snprintf(number,(size_t)bytes+1,"%.*Lf",f->precision,value)!=bytes) {
    free(number); errno=EINVAL; return -1;
  }
  size_t integer=0;
  while(number[integer]>='0' && number[integer]<='9') ++integer;
  const char *symbol=f->symbol ? (f->international ? lc->int_curr_symbol : lc->currency_symbol) : "";
  size_t symbol_len=strlen(symbol);
  if(symbol_len && symbol[symbol_len-1]==' ') --symbol_len;
  bool before=lc->p_cs_precedes==1;
  size_t space=symbol_len && (f->international || lc->p_sep_by_space==1);
  size_t fills=f->left_digits>(int)integer ? f->left_digits-integer : 0;
  bool grouped=f->grouped && integer && *lc->mon_thousands_sep;
  size_t separators=grouped ? (integer-1)/3 : 0;
  if(grouped && fills) fills+=((integer+fills-1)/3)-separators;
  size_t signs=negative || f->align_sign ? (f->parentheses ? 2 : 1) : 0;
  size_t length=(size_t)bytes+symbol_len+space+fills+separators+signs;
  size_t width=length>(size_t)f->width ? length : (size_t)f->width;
  if(width>=size) { free(number); errno=E2BIG; return -1; }
  memset(out,' ',width);
  char *p=out+(f->left ? 0 : width-length);
  if(signs) *p++=negative ? (f->parentheses ? '(' : '-') : ' ';
  if(before) { memcpy(p,symbol,symbol_len); p+=symbol_len; p+=space; }
  memset(p,f->fill,fills); p+=fills;
  for(size_t i=0;i<integer;++i) {
    if(grouped && i && (integer-i)%3==0) *p++=lc->mon_thousands_sep[0];
    *p++=number[i];
  }
  if(integer<(size_t)bytes) {
    if(integer) {
      *p++=*lc->mon_decimal_point ? *lc->mon_decimal_point : '.';
      ++integer;
    }
    memcpy(p,number+integer,(size_t)bytes-integer);
    p+=(size_t)bytes-integer;
  }
  if(!before) { p+=space; memcpy(p,symbol,symbol_len); p+=symbol_len; }
  if(signs==2) *p=negative ? ')' : ' ';
  free(number);
  return (ssize_t)width;
}

static ssize_t format_money(char *out, size_t size, locale_t loc, const char *fmt, va_list ap) {
  if(!size) { errno=E2BIG; return -1; }
  struct lconv lc;
  __menios_lconv(loc,&lc);
  size_t pos=0;
  while(*fmt) {
    if(*fmt!='%' || *++fmt=='%') {
      if(pos>=size-1) { errno=E2BIG; return -1; }
      out[pos++]=*fmt++;
      continue;
    }
    struct money_format f={.fill=' ',.grouped=true,.symbol=true,
                           .precision=lc.frac_digits==CHAR_MAX ? 2 : lc.frac_digits};
    if(!conversion(&fmt,&f)) { errno=EINVAL; return -1; }
    long double value=f.extended ? va_arg(ap,long double) : va_arg(ap,double);
    ssize_t n=amount(out+pos,size-pos,value,&lc,&f);
    if(n<0) return -1;
    pos+=(size_t)n;
  }
  out[pos]=0;
  return (ssize_t)pos;
}
ssize_t strfmon(char *out,size_t n,const char *fmt,...) {
  va_list ap;
  va_start(ap,fmt);
  ssize_t result=format_money(out,n,NULL,fmt,ap);
  va_end(ap);
  return result;
}
ssize_t strfmon_l(char *out,size_t n,locale_t loc,const char *fmt,...) {
  va_list ap;
  va_start(ap,fmt);
  ssize_t result=format_money(out,n,loc,fmt,ap);
  va_end(ap);
  return result;
}
