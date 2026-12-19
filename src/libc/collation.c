#include "locale_internal.h"
#include "../../vendor/utf8proc/utf8proc.h"
#include <menios/unicode.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

struct key { char *out; size_t cap, used; };
static void append(struct key *k, unsigned byte) {
  if(k->used < k->cap) k->out[k->used] = (char)byte;
  ++k->used;
}

/* Each primary weight has three base-254 digits. 0 terminates a key and
 * 1 separates levels; unsigned byte comparison therefore preserves order. */
static size_t transform(char *dst, const char *s, size_t n, enum locale_id id) {
  if(id == LOCALE_C || !*s) {
    size_t len = strlen(s);
    if(n) memcpy(dst,s,len < n ? len+1 : n);
    return len;
  }
  uint8_t *fold = NULL, *exact = NULL;
  int options = UTF8PROC_DECOMPOSE | UTF8PROC_NULLTERM;
  ptrdiff_t rc = utf8proc_map((const uint8_t *)s,0,&fold,options | UTF8PROC_CASEFOLD);
  if(rc >= 0) rc = utf8proc_map((const uint8_t *)s,0,&exact,options);
  if(rc < 0) {
    free(fold);
    errno = rc == UTF8PROC_ERROR_NOMEM ? ENOMEM : EILSEQ;
    if(n) dst[0] = 0;
    return (size_t)-1;
  }
  struct key key = {dst,n,0};
  const char *p = (const char *)fold;
  while(*p) {
    uint32_t cp;
    size_t used;
    utf8_decode(p,&cp,&used);
    p += used;
    if(unicode_combining_class(cp)) continue;
    uint32_t weight = 2*cp;
    if(id == LOCALE_ES_ES && cp == 'n') {
      const char *mark = p;
      while(*mark) {
        uint32_t next;
        utf8_decode(mark,&next,&used);
        if(!unicode_combining_class(next)) break;
        if(next == 0x303) { ++weight; break; }
        mark += used;
      }
    }
    append(&key,2+weight/(254*254));
    append(&key,2+weight/254%254);
    append(&key,2+weight%254);
  }
  append(&key,1);
  for(const uint8_t *b=fold; *b; ++b) append(&key,*b);
  append(&key,1);
  for(const uint8_t *b=exact; *b; ++b) append(&key,*b);
  if(key.used < n) dst[key.used] = 0;
  free(exact);
  free(fold);
  return key.used;
}

size_t strxfrm_l(char *dst,const char *s,size_t n,locale_t loc) {
  return transform(dst,s,n,__menios_locale_id(loc,LC_COLLATE));
}
size_t strxfrm(char *dst,const char *s,size_t n) { return strxfrm_l(dst,s,n,NULL); }

static char *make_key(const char *s, enum locale_id id) {
  size_t n = transform(NULL,s,0,id);
  if(n == (size_t)-1) return NULL;
  char *key = malloc(n+1);
  if(key && transform(key,s,n+1,id) != n) { free(key); return NULL; }
  return key;
}

int strcoll_l(const char *a, const char *b, locale_t loc) {
  enum locale_id id = __menios_locale_id(loc,LC_COLLATE);
  if(id == LOCALE_C) return strcmp(a,b);
  char *left = make_key(a,id);
  char *right = left ? make_key(b,id) : NULL;
  int cmp = right ? strcmp(left,right) : strcmp(a,b);
  free(left);
  free(right);
  return cmp;
}
int strcoll(const char *a,const char *b) {
  return strcoll_l(a,b,NULL);
}
