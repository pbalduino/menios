#include "locale_internal.h"
#include <langinfo.h>
#include <limits.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <menios/pthread_internal.h>

/* Two bits per category. Publish all six categories as one atomic snapshot. */
struct __locale_struct { unsigned categories; };
struct profile {
  char *name, *decimal, *thousands, *currency, *symbol, *currency_info;
  char *date, *time, *datetime, *yes, *no, *am, *pm;
  char *day[7], *abday[7], *month[12], *abmonth[12];
  char *errors[6];
  char precedes, space;
};
static const struct profile profiles[] = {
#include "locales.inc"
};
static const char *const variables[] = {
  "LC_CTYPE","LC_NUMERIC","LC_TIME","LC_COLLATE","LC_MONETARY","LC_MESSAGES"
};
static unsigned global_categories;
static struct pthread_context *context(void) {
#ifdef MENIOS_HOST_TEST
  static _Thread_local struct pthread_context ctx;
  return &ctx;
#else
  return __menios_pthread_context();
#endif
}

static unsigned snapshot(locale_t loc) {
  if(!loc) loc = context()->locale;
  if(!loc || loc == LC_GLOBAL_LOCALE) return __atomic_load_n(&global_categories, __ATOMIC_ACQUIRE);
  return loc->categories;
}

static unsigned field(unsigned categories, int category) { return (categories >> (2*category)) & 3; }

enum locale_id __menios_locale_id(locale_t loc, int category) { return field(snapshot(loc), category); }
const char *__menios_locale_name(int category) { return profiles[__menios_locale_id(NULL, category)].name; }

static int identify(const char *name, size_t n) {
  const char *dot = memchr(name, '.', n);
  if(dot) {
    size_t suffix = n - (size_t)(dot-name);
    if(!((suffix == 6 && !strncasecmp(dot,".UTF-8",6)) ||
         (suffix == 5 && !strncasecmp(dot,".UTF8",5)))) return -1;
    n = dot-name;
  }
  if((n == 1 && *name == 'C') || (n == 5 && !memcmp(name,"POSIX",5))) return LOCALE_C;
  for(int id = LOCALE_EN_US; id <= LOCALE_PT_BR; ++id)
    if(n == 5 && !memcmp(name, profiles[id].name, n)) return id;
  return -1;
}

const char *__menios_locale_alias(const char *name) {
  int id = identify(name,strlen(name));
  return id >= 0 ? profiles[id].name : name;
}

static const char *from_environment(int category) {
  const char *value = getenv("LC_ALL");
  if(!value || !*value) value = getenv(variables[category]);
  if(!value || !*value) value = getenv("LANG");
  return value && *value ? value : "C";
}

/* LC_ALL queries return a semicolon-delimited list in LC_* enum order
 * when the categories differ. Only a complete list may be restored. */
static int selection(int mask, const char *name, unsigned *bits, unsigned *changed) {
  bool mixed = strchr(name,';') != NULL;
  if(mixed && mask != LC_ALL_MASK) return -1;
  const char *p = name;
  *bits = *changed = 0;
  for(int i = 0; i < LC_ALL; ++i) {
    if(!(mask & (1 << i))) continue;
    const char *value = !*name ? from_environment(i) : p;
    const char *end = mixed ? strchr(value,';') : NULL;
    if(mixed && ((i < LC_ALL-1) != (end != NULL))) return -1;
    int id = identify(value, end ? (size_t)(end-value) : strlen(value));
    if(id < 0) return -1;
    *bits |= (unsigned)id << (2*i);
    *changed |= 3u << (2*i);
    if(end) p = end + 1;
  }
  return 0;
}

char *setlocale(int category, const char *name) {
  if(category < 0 || category > LC_ALL) { errno = EINVAL; return NULL; }
  unsigned categories = snapshot(LC_GLOBAL_LOCALE);
  if(name) {
    unsigned bits, mask;
    if(selection(category == LC_ALL ? LC_ALL_MASK : 1 << category, name, &bits, &mask)) {
      errno = ENOENT;
      return NULL;
    }
    unsigned updated;
    do { updated = (categories & ~mask) | bits; }
    while(!__atomic_compare_exchange_n(&global_categories, &categories, updated, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    categories = updated;
  }
  if(category != LC_ALL) return profiles[field(categories,category)].name;
  if(categories == field(categories,0) * 0x555u) return profiles[field(categories,0)].name;
  char *result = context()->locale_query;
  char *pos = result;
  for(int i=0; i<LC_ALL; ++i) {
    if(i) *pos++ = ';';
    const char *part = profiles[field(categories,i)].name;
    size_t n = strlen(part);
    memcpy(pos,part,n);
    pos += n;
  }
  *pos = 0;
  return result;
}

locale_t newlocale(int mask, const char *name, locale_t base) {
  if(!name || (mask & ~LC_ALL_MASK) || base == LC_GLOBAL_LOCALE) { errno=EINVAL; return NULL; }
  unsigned bits, changed;
  if(selection(mask,name,&bits,&changed)) { errno=ENOENT; return NULL; }
  unsigned categories = base ? base->categories : 0;
  if(!base) base = malloc(sizeof(*base));
  if(base) base->categories = (categories & ~changed) | bits;
  return base;
}
locale_t duplocale(locale_t loc) {
  if(!loc) { errno=EINVAL; return NULL; }
  locale_t copy = malloc(sizeof(*copy));
  if(copy) copy->categories = snapshot(loc);
  return copy;
}
void freelocale(locale_t loc) { free(loc); }
locale_t uselocale(locale_t loc) {
  locale_t *slot = &context()->locale;
  locale_t old = *slot ? *slot : LC_GLOBAL_LOCALE;
  if(loc) *slot = loc;
  return old;
}

void __menios_lconv(locale_t loc, struct lconv *lc) {
  unsigned categories = snapshot(loc);
  const struct profile *n = &profiles[field(categories,LC_NUMERIC)];
  const struct profile *m = &profiles[field(categories,LC_MONETARY)];
  char fraction = *m->symbol ? 2 : CHAR_MAX;
  char before = *m->symbol ? m->precedes : CHAR_MAX;
  char space = *m->symbol ? m->space : CHAR_MAX;
  char sign = *m->symbol ? 1 : CHAR_MAX;
  *lc = (struct lconv){
    .decimal_point=n->decimal, .thousands_sep=n->thousands, .grouping=*n->thousands ? "\3" : "",
    .currency_symbol=m->symbol, .int_curr_symbol=m->currency, .mon_decimal_point=*m->symbol ? m->decimal : "",
    .mon_thousands_sep=m->thousands, .mon_grouping=*m->symbol ? "\3" : "",
    .positive_sign="", .negative_sign=*m->symbol ? "-" : "", .frac_digits=fraction, .int_frac_digits=fraction,
    .p_cs_precedes=before, .n_cs_precedes=before, .p_sep_by_space=space, .n_sep_by_space=space,
    .p_sign_posn=sign, .n_sign_posn=sign, .int_p_cs_precedes=before, .int_n_cs_precedes=before,
    .int_p_sep_by_space=*m->symbol ? 1 : CHAR_MAX,.int_n_sep_by_space=*m->symbol ? 1 : CHAR_MAX,.int_p_sign_posn=sign,.int_n_sign_posn=sign
  };
}
struct lconv *localeconv(void) {
  struct lconv *result = &context()->conventions;
  __menios_lconv(NULL,result);
  return result;
}

char *nl_langinfo_l(nl_item item, locale_t loc) {
  const struct profile *time = &profiles[__menios_locale_id(loc, LC_TIME)];
  if(item >= DAY_1 && item <= DAY_7) return time->day[item-DAY_1];
  if(item >= ABDAY_1 && item <= ABDAY_7) return time->abday[item-ABDAY_1];
  if(item >= MON_1 && item <= MON_12) return time->month[item-MON_1];
  if(item >= ABMON_1 && item <= ABMON_12) return time->abmonth[item-ABMON_1];
  switch(item) {
    case CODESET: return "UTF-8";
    case D_FMT: return time->date;
    case T_FMT: return time->time;
    case D_T_FMT: return time->datetime;
    case T_FMT_AMPM: return "%I:%M:%S %p";
    case AM_STR: return time->am;
    case PM_STR: return time->pm;
    case RADIXCHAR: return profiles[__menios_locale_id(loc, LC_NUMERIC)].decimal;
    case THOUSEP: return profiles[__menios_locale_id(loc, LC_NUMERIC)].thousands;
    case CRNCYSTR: return profiles[__menios_locale_id(loc, LC_MONETARY)].currency_info;
    case YESEXPR: return profiles[__menios_locale_id(loc, LC_MESSAGES)].yes;
    case NOEXPR: return profiles[__menios_locale_id(loc, LC_MESSAGES)].no;
    default: return "";
  }
}
char *nl_langinfo(nl_item item) { return nl_langinfo_l(item,NULL); }

/* The built-in profiles have a single-byte radix and grouping separator. */
char __menios_numeric_radix(void) { return nl_langinfo(RADIXCHAR)[0]; }
char __menios_numeric_separator(void) { return nl_langinfo(THOUSEP)[0]; }

const char *__menios_error_translation(int number) {
  static const int codes[] = {ENOENT,EACCES,EINVAL,ENOMEM,ENOSPC,EEXIST};
  const struct profile *p = &profiles[__menios_locale_id(NULL,LC_MESSAGES)];
  if(p->errors[0]) {
    for(size_t i=0; i<sizeof(codes)/sizeof(codes[0]); ++i)
      if(codes[i]==number) return p->errors[i];
  }
  return NULL;
}
