#include <menios/unicode.h>
#include <string.h>
#include "../../vendor/utf8proc/utf8proc.h"
#ifdef MENIOS_KERNEL
#include <kernel/heap.h>
#define release kfree
#else
#define release free
#endif

static size_t normalize(const char *input, char *output, size_t cap, int form) {
  uint8_t *mapped = NULL;
  if (!input) return (size_t)-1;
  ptrdiff_t n = utf8proc_map((const uint8_t *)input, 0, &mapped, form | UTF8PROC_NULLTERM);
  if (n < 0) return (size_t)-1;
  size_t result = (size_t)n;
  if (output) {
    if (result < cap) memcpy(output, mapped, result + 1);
    else result = (size_t)-1;
  }
  release(mapped);
  return result;
}

size_t unicode_normalize_nfc(const char *s, char *out, size_t cap) {
  return normalize(s, out, cap, UTF8PROC_COMPOSE);
}
size_t unicode_normalize_nfd(const char *s, char *out, size_t cap) {
  return normalize(s, out, cap, UTF8PROC_DECOMPOSE);
}

int unicode_width(uint32_t cp) { return utf8proc_charwidth(cp); }
int unicode_combining_class(uint32_t cp) { return utf8proc_get_property(cp)->combining_class; }
bool unicode_is_alpha(uint32_t cp) {
  int category = utf8proc_category(cp);
  return category >= UTF8PROC_CATEGORY_LU && category <= UTF8PROC_CATEGORY_LO;
}
bool unicode_is_numeric(uint32_t cp) {
  int category = utf8proc_category(cp);
  return category >= UTF8PROC_CATEGORY_ND && category <= UTF8PROC_CATEGORY_NO;
}
uint32_t unicode_compose_pair(uint32_t base, uint32_t mark) {
  int32_t pair[] = {(int32_t)base, (int32_t)mark};
  return utf8proc_normalize_utf32(pair, 2, UTF8PROC_COMPOSE) == 1 ? (uint32_t)pair[0] : 0;
}

enum letter_case { UPPER, LOWER, TITLE };
static size_t change_case(const char *s, char *out, size_t cap, enum letter_case form) {
  if (!s) return (size_t)-1;
  if (out && change_case(s, NULL, 0, form) >= cap) return (size_t)-1;
  size_t total = 0;
  bool word_start = true;
  while (*s) {
    uint32_t cp;
    size_t used;
    if (utf8_decode(s, &cp, &used)) return (size_t)-1;
    int32_t mapped;
    if (form == UPPER) mapped = utf8proc_toupper(cp);
    else if (form == TITLE && word_start) mapped = utf8proc_totitle(cp);
    else mapped = utf8proc_tolower(cp);
    if (!unicode_combining_class(cp)) word_start = !unicode_is_alpha(cp);
    char bytes[4];
    size_t n = utf8_encode(mapped, bytes);
    if (out) memcpy(out + total, bytes, n);
    total += n;
    s += used;
  }
  if (out) out[total] = 0;
  return total;
}
size_t unicode_to_upper(const char *s, char *out, size_t cap) { return change_case(s,out,cap,UPPER); }
size_t unicode_to_lower(const char *s, char *out, size_t cap) { return change_case(s,out,cap,LOWER); }
size_t unicode_to_title(const char *s, char *out, size_t cap) { return change_case(s,out,cap,TITLE); }

static uint32_t next_base(const char **s) {
  uint32_t cp = 0;
  size_t used;
  while (**s) {
    utf8_decode(*s, &cp, &used); /* input has already been normalized */
    *s += used;
    if (!unicode_combining_class(cp)) return cp;
  }
  return 0;
}

int unicode_compare(const char *left, const char *right, bool fold, int *order) {
  if (!left || !right || !order) return -1;
  uint8_t *a = NULL, *b = NULL;
  int options = UTF8PROC_NULLTERM | UTF8PROC_DECOMPOSE | UTF8PROC_CASEFOLD;
  int status = -1;
  if (utf8proc_map((const uint8_t *)left, 0, &a, options) < 0 ||
      utf8proc_map((const uint8_t *)right, 0, &b, options) < 0) goto done;
  const char *x = (const char *)a, *y = (const char *)b;
  uint32_t p, q;
  do {
    p = next_base(&x);
    q = next_base(&y);
  } while (p && p == q);
  int cmp = p == q ? strcmp((const char *)a, (const char *)b) : (p < q ? -1 : 1);
  if (!cmp && !fold) {
    release(a);
    release(b);
    a = utf8proc_NFD((const uint8_t *)left);
    b = utf8proc_NFD((const uint8_t *)right);
    if (!a || !b) goto done;
    cmp = strcmp((const char *)a, (const char *)b);
  }
  *order = cmp;
  status = 0;
done:
  release(a);
  release(b);
  return status;
}
