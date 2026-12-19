#include "locale_internal.h"
#include <nl_types.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <limits.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define BAD_CATALOG ((nl_catd)-1)
struct message { int set, id; char *text; };
struct __menios_catalog {
  char *data;
  size_t count;
  struct message entries[];
};

/* Each line contains set, message number and UTF-8 text separated by tabs. */
static int number(char **s) {
  int n = 0;
  while(**s >= '0' && **s <= '9') {
    int digit = *(*s)++ - '0';
    if(n > (INT_MAX-digit)/10) return -1;
    n = n*10 + digit;
  }
  if(!n || **s != '\t') return -1;
  ++*s;
  return n;
}

static nl_catd load_catalog(const char *path) {
  int fd = open(path,O_RDONLY);
  if(fd < 0) return BAD_CATALOG;
  struct stat st;
  char *data = NULL;
  nl_catd cat = NULL;
  if(fstat(fd,&st)) goto fail;
  if(!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 1024*1024) {
    errno = EBADMSG;
    goto fail;
  }
  size_t len = (size_t)st.st_size;
  data = malloc(len+1);
  if(!data) goto fail;
  for(size_t at=0; at<len;) {
    ssize_t got = read(fd,data+at,len-at);
    if(got < 0 && errno == EINTR) continue;
    if(got <= 0) { if(!got) errno=EBADMSG; goto fail; }
    at += (size_t)got;
  }
  data[len] = 0;
  if(memchr(data,0,len) || !utf8_validate(data,len)) { errno=EBADMSG; goto fail; }
  size_t lines = 1;
  for(size_t i=0; i<len; ++i) if(data[i]=='\n') ++lines;
  cat = malloc(sizeof(*cat)+lines*sizeof(struct message));
  if(!cat) goto fail;
  cat->data = data;
  cat->count = 0;
  for(char *p=data; *p;) {
    char *next = strchr(p,'\n');
    if(next) *next++ = 0;
    if(*p && *p != '#') {
      struct message *m = &cat->entries[cat->count++];
      m->set = number(&p);
      m->id = number(&p);
      if(m->set < 0 || m->id < 0) { errno=EBADMSG; goto fail; }
      m->text = p;
    }
    if(!next) break;
    p = next;
  }
  close(fd);
  return cat;
fail: {
    int error = errno;
    close(fd);
    free(data);
    free(cat);
    errno = error;
    return BAD_CATALOG;
  }
}

static bool expand(char path[PATH_MAX], const char *start, const char *end,
                   const char *name, const char *language) {
  const char *region = strchr(language,'_'), *codeset = strchr(language,'.');
  const char *finish = language+strlen(language);
  size_t used = 0;
  if(start == end) { start = "%N"; end = start+2; }
  while(start < end) {
    const char *value = start++;
    size_t n = 1;
    if(*value == '%' && start < end) {
      switch(*start++) {
        case '%': break;
        case 'N': value=name; n=strlen(name); break;
        case 'L': value=language; n=finish-language; break;
        case 'l': value=language; n=(region ? region : codeset ? codeset : finish)-language; break;
        case 't': value=region ? region+1 : finish; n=(region && codeset ? codeset : finish)-value; break;
        case 'c': value=codeset ? codeset+1 : finish; n=finish-value; break;
        default: return false;
      }
    }
    if(n >= PATH_MAX-used) return false;
    memcpy(path+used,value,n);
    used+=n;
  }
  path[used]=0;
  return true;
}

nl_catd catopen(const char *name, int flags) {
  if(!name || !*name || (flags && flags != NL_CAT_LOCALE)) { errno=EINVAL; return BAD_CATALOG; }
  if(strchr(name,'/')) return load_catalog(name);
  /* getenv uses per-thread scratch storage. Copy LANG before reading NLSPATH. */
  char language[64];
  const char *selected = flags ? __menios_locale_name(LC_MESSAGES) : getenv("LANG");
  if(!selected || !*selected || !strcmp(selected,"POSIX")) selected="C";
  if(strlen(selected)>=sizeof(language)) { errno=ENAMETOOLONG; return BAD_CATALOG; }
  strcpy(language,selected);
  const char *search = getenv("NLSPATH");
  if(!search) search="/usr/share/locale/%L/LC_MESSAGES/%N.cat";
  /* For the default layout, resolve accepted aliases such as pt_BR and pt_BR.utf8. */
  if(!flags && !strcmp(search,"/usr/share/locale/%L/LC_MESSAGES/%N.cat")) {
    const char *canonical = __menios_locale_alias(language);
    if(canonical != language) strcpy(language,canonical);
  }
  for(;;) {
    const char *colon = strchr(search,':');
    char path[PATH_MAX];
    if(expand(path,search,colon ? colon : search+strlen(search),name,language)) {
      nl_catd cat = load_catalog(path);
      if(cat != BAD_CATALOG || (errno != ENOENT && errno != ENOTDIR)) return cat;
    }
    if(!colon) break;
    search=colon+1;
  }
  errno=ENOENT;
  return BAD_CATALOG;
}

char *catgets(nl_catd cat, int set, int id, const char *fallback) {
  if(cat && cat != BAD_CATALOG) {
    for(size_t i=0; i<cat->count; ++i)
      if(cat->entries[i].set == set && cat->entries[i].id == id) return cat->entries[i].text;
  }
  errno=cat && cat!=BAD_CATALOG ? ENOMSG : EBADF;
  return (char *)fallback;
}
int catclose(nl_catd cat) {
  if(!cat || cat==BAD_CATALOG) { errno=EBADF; return -1; }
  free(cat->data);
  free(cat);
  return 0;
}
