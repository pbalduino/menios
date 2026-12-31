#include <wchar.h>
#include <errno.h>
#include <limits.h>
#include "stdio_private.h"

// The vendored formatter has hidden visibility on its internal errno import.
int* __menios_wide_errno_location(void) { return &errno; }

wint_t fgetwc(FILE* stream) {
  STREAM_GUARD(stream);
  if(fwide(stream, 1) <= 0) { return WEOF; }
  mbstate_t state = {0};
  wchar_t wc;
  for(;;) {
    unsigned char byte;
    if(!__menios_wide_read(stream, &byte, 1)) {
      if(!mbsinit(&state) && !ferror(stream)) { __menios_wide_encoding_error(stream); }
      return WEOF;
    }
    size_t n = mbrtowc(&wc, (char*)&byte, 1, &state);
    if(n == (size_t)-1) { __menios_wide_encoding_error(stream); return WEOF; }
    if(n != (size_t)-2) { return wc; }
  }
}

wint_t fputwc(wchar_t wc, FILE* stream) {
  STREAM_GUARD(stream);
  if(fwide(stream, 1) <= 0) { return WEOF; }
  char bytes[MB_LEN_MAX];
  size_t n = wcrtomb(bytes, wc, NULL);
  if(n == (size_t)-1) { __menios_wide_encoding_error(stream); return WEOF; }
  return __menios_wide_write(stream, (unsigned char*)bytes, n) == n ? (wint_t)wc : WEOF;
}

wint_t ungetwc(wint_t wc, FILE* stream) {
  STREAM_GUARD(stream);
  if(wc == WEOF || fwide(stream, 1) <= 0) { return WEOF; }
  char bytes[MB_LEN_MAX];
  size_t n = wcrtomb(bytes, wc, NULL);
  if(n == (size_t)-1 || __menios_wide_unread(stream, (unsigned char*)bytes, n) < 0) { return WEOF; }
  return wc;
}

wchar_t* fgetws(wchar_t* dst, int n, FILE* stream) {
  STREAM_GUARD(stream);
  if(n < 1 || fwide(stream, 1) <= 0) { return NULL; }
  int i = 0;
  while(i < n-1) {
    wint_t wc = fgetwc(stream);
    if(wc == WEOF) {
      if(!i || ferror(stream)) { return NULL; }
      break;
    }
    dst[i++] = wc;
    if(wc == L'\n') { break; }
  }
  dst[i] = 0;
  return dst;
}

int fputws(const wchar_t* s, FILE* stream) {
  STREAM_GUARD(stream);
  if(fwide(stream, 1) <= 0) { return -1; }
  while(*s) { if(fputwc(*s++, stream) == WEOF) { return -1; } }
  return 0;
}

wint_t getwc(FILE* stream) { return fgetwc(stream); }
wint_t getwchar(void) { return fgetwc(stdin); }
wint_t putwc(wchar_t wc, FILE* stream) { return fputwc(wc, stream); }
wint_t putwchar(wchar_t wc) { return fputwc(wc, stdout); }

int vfwprintf(FILE* stream, const wchar_t* fmt, va_list args) {
  STREAM_GUARD(stream);
  if(fwide(stream, 1) <= 0) { return -1; }
  return __menios_format_wstream(stream, fmt, args, 0);
}

int vfwscanf(FILE* stream, const wchar_t* fmt, va_list args) {
  STREAM_GUARD(stream);
  if(fwide(stream, 1) <= 0) { return EOF; }
  return __menios_format_wstream(stream, fmt, args, 1);
}

int vwprintf(const wchar_t* fmt, va_list args) { return vfwprintf(stdout, fmt, args); }
int vwscanf(const wchar_t* fmt, va_list args) { return vfwscanf(stdin, fmt, args); }

int fwprintf(FILE* stream, const wchar_t* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int result = vfwprintf(stream, fmt, args);
  va_end(args);
  return result;
}

int fwscanf(FILE* stream, const wchar_t* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int result = vfwscanf(stream, fmt, args);
  va_end(args);
  return result;
}

int swprintf(wchar_t* dest, size_t n, const wchar_t* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int result = vswprintf(dest, n, fmt, args);
  va_end(args);
  return result;
}

int swscanf(const wchar_t* s, const wchar_t* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int result = vswscanf(s, fmt, args);
  va_end(args);
  return result;
}

int wprintf(const wchar_t* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int result = vwprintf(fmt, args);
  va_end(args);
  return result;
}

int wscanf(const wchar_t* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int result = vwscanf(fmt, args);
  va_end(args);
  return result;
}
