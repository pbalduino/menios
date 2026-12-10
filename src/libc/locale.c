#ifndef MENIOS_KERNEL

#include <limits.h>
#include <errno.h>
#include <menios/pthread_internal.h>
#include <locale.h>
#include <string.h>

static char current_locale[] = "C";

static struct lconv current_localeconv = {
  .decimal_point = ".",
  .thousands_sep = "",
  .grouping = "",
  .int_curr_symbol = "",
  .currency_symbol = "",
  .mon_decimal_point = "",
  .mon_thousands_sep = "",
  .mon_grouping = "",
  .positive_sign = "",
  .negative_sign = "",
  .int_frac_digits = CHAR_MAX,
  .frac_digits = CHAR_MAX,
  .p_cs_precedes = CHAR_MAX,
  .p_sep_by_space = CHAR_MAX,
  .n_cs_precedes = CHAR_MAX,
  .n_sep_by_space = CHAR_MAX,
  .p_sign_posn = CHAR_MAX,
  .n_sign_posn = CHAR_MAX,
  .int_p_cs_precedes = CHAR_MAX,
  .int_p_sep_by_space = CHAR_MAX,
  .int_n_cs_precedes = CHAR_MAX,
  .int_n_sep_by_space = CHAR_MAX,
  .int_p_sign_posn = CHAR_MAX,
  .int_n_sign_posn = CHAR_MAX,
};

char* setlocale(int category, const char* locale) {
  if(category < LC_CTYPE || category > LC_ALL) {
    return NULL;
  }

  if(locale == NULL) {
    return current_locale;
  }

  if(locale[0] == '\0' || strcmp(locale, "C") == 0 || strcmp(locale, "POSIX") == 0) {
    return current_locale;
  }

  return NULL;
}

struct lconv* localeconv(void) {
  return &current_localeconv;
}

// All supported categories share the immutable C locale.
static char c_locale_token;
#define C_LOCALE ((locale_t)&c_locale_token)

locale_t newlocale(int mask, const char* name, locale_t base) {
  if(!name || (mask & ~LC_ALL_MASK) || (base && base != C_LOCALE)) { errno = EINVAL; return NULL; }
  if(*name && strcmp(name, "C") && strcmp(name, "POSIX")) { errno = ENOENT; return NULL; }
  return C_LOCALE;
}

locale_t duplocale(locale_t locale) {
  if(locale == LC_GLOBAL_LOCALE || locale == C_LOCALE) { return C_LOCALE; }
  errno = EINVAL;
  return NULL;
}

void freelocale(locale_t locale) { (void)locale; }

locale_t uselocale(locale_t locale) {
#ifdef MENIOS_HOST_TEST
  static _Thread_local locale_t selection;
  locale_t* slot = &selection;
#else
  locale_t* slot = &__menios_pthread_context()->locale;
#endif
  locale_t old = *slot ? *slot : LC_GLOBAL_LOCALE;
  if(locale && locale != LC_GLOBAL_LOCALE && locale != C_LOCALE) { errno = EINVAL; return NULL; }
  if(locale) { *slot = locale; }
  return old;
}

int strcoll_l(const char* a, const char* b, locale_t locale) {
  (void)locale;
  return strcoll(a, b);
}

size_t strftime_l(char* dest, size_t max, const char* format, const struct tm* tm, locale_t locale) {
  (void)locale;
  return strftime(dest, max, format, tm);
}

#endif
