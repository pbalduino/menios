#include <errno.h>
#include <limits.h>
#include <menios/pthread_internal.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int mbsinit(const mbstate_t* state) { return !state || !state->count; }

wint_t btowc(int c) { return (unsigned)c < 128 ? (wint_t)c : WEOF; }
int wctob(wint_t wc) { return wc < 128 ? (int)wc : EOF; }

size_t mbrtowc(wchar_t* out, const char* s, size_t n, mbstate_t* state) {
  if(!state) { state = &__menios_pthread_context()->mbrtowc_state; }
  if(!s) { s = ""; n = 1; out = NULL; }
  uint32_t scalar;
  size_t used, previous = state->count;
  if(previous > sizeof(state->prefix)) { goto invalid; }
  if(!n) { return (size_t)-2; }

  char bytes[4];
  if(previous) {
    memcpy(bytes, state->prefix, previous);
    // Read only through the current scalar, even when n exceeds strlen(s).
    do {
      bytes[state->count++] = *s++;
      int rc = utf8_decode_n(bytes, state->count, &scalar, &used);
      if(rc == 0) { goto complete; }
      if(rc == -1) { goto invalid; }
    } while(--n && state->count < sizeof(bytes));
    memcpy(state->prefix, bytes, state->count);
    return (size_t)-2;
  }
  int rc = utf8_decode_n(s, n, &scalar, &used);
  if(rc == -1) { goto invalid; }
  if(rc == -2) {
    memcpy(state->prefix, s, n);
    state->count = n;
    return (size_t)-2;
  }
complete:
  state->count = 0;
  if(out) { *out = scalar; }
  return scalar ? used - previous : 0;
invalid:
  state->count = 0;
  errno = EILSEQ;
  return (size_t)-1;
}

size_t mbrlen(const char* s, size_t n, mbstate_t* ps) {
  return mbrtowc(NULL, s, n, ps ? ps : &__menios_pthread_context()->mbrlen_state);
}

size_t wcrtomb(char* s, wchar_t wc, mbstate_t* ps) {
  if(ps) { ps->count = 0; }
  if(!s) { return 1; }
  size_t n = utf8_encode((uint32_t)wc, s);
  if(n) { return n; }
  errno = EILSEQ;
  return (size_t)-1;
}

int mbtowc(wchar_t* out, const char* s, size_t n) {
  mbstate_t state = {0};
  if(!s) { return 0; }
  size_t len = mbrtowc(out, s, n, &state);
  if(len > MB_LEN_MAX) { errno = EILSEQ; return -1; }
  return (int)len;
}
int mblen(const char* s, size_t n) { return mbtowc(NULL, s, n); }
int wctomb(char* dest, wchar_t wc) { return dest ? (int)wcrtomb(dest, wc, NULL) : 0; }

size_t mbsrtowcs(wchar_t* dest, const char** src, size_t max, mbstate_t* ps) {
  if(!ps) { ps = &__menios_pthread_context()->mbsrtowcs_state; }
  mbstate_t copy = *ps;
  const char* s = *src;
  size_t count = 0;
  while(!dest || count < max) {
    wchar_t wc;
    size_t n = mbrtowc(&wc, s, MB_LEN_MAX, dest ? ps : &copy);
    if(n == (size_t)-1) { return n; }
    if(dest) {
      dest[count] = wc;
      *src = n ? s + n : NULL;
    }
    if(!n) { break; }
    s += n;
    ++count;
  }
  return count;
}

size_t wcsrtombs(char* dest, const wchar_t** src, size_t max, mbstate_t* ps) {
  const wchar_t* s = *src;
  size_t count = 0;
  while(!dest || count < max) {
    char buf[MB_LEN_MAX];
    size_t n = wcrtomb(buf, *s, dest ? ps : NULL);
    if(n == (size_t)-1) { return n; }
    if(dest) {
      if(n > max - count) { break; }
      memcpy(dest + count, buf, n);
      *src = *s ? s + 1 : NULL;
    }
    if(!*s++) { break; }
    count += n;
  }
  return count;
}

size_t mbstowcs(wchar_t* dest, const char* src, size_t max) {
  mbstate_t ps = {0};
  if(!src) { errno = EINVAL; return (size_t)-1; }
  return mbsrtowcs(dest, &src, max, &ps);
}

size_t wcstombs(char* dest, const wchar_t* src, size_t max) {
  if(!src) { errno = EINVAL; return (size_t)-1; }
  return wcsrtombs(dest, &src, max, NULL);
}
