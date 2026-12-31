#include "unity.h"
#include "../user/libc/stdio_private.h"
#include <menios/pthread_internal.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

static unsigned char bytes[80];
static size_t pos, end;
static int orientation, error;
static struct pthread_context ctx;
struct pthread_context* __menios_pthread_context(void) { return &ctx; }
void __menios_stream_enter(struct __menios_cleanup* g, FILE* f) {
  (void)g;
  (void)f;
}
void __menios_stream_leave(struct __menios_cleanup* g) { (void)g; }
int fwide(FILE* f, int mode) {
  (void)f;
  if (!orientation)
    orientation = mode;
  return orientation;
}
int ferror(FILE* f) {
  (void)f;
  return error;
}
void __menios_wide_encoding_error(void* f) {
  (void)f;
  error = 1;
}
size_t __menios_wide_read(void* f, unsigned char* b, size_t n) {
  (void)f;
  if (n > end - pos)
    n = end - pos;
  memcpy(b, bytes + pos, n);
  pos += n;
  return n;
}
size_t __menios_wide_write(void* f, const unsigned char* b, size_t n) {
  (void)f;
  if (n > sizeof(bytes) - end)
    return 0;
  memcpy(bytes + end, b, n);
  end += n;
  return n;
}
int __menios_wide_unread(void* f, const unsigned char* b, size_t n) {
  (void)f;
  if (n > pos)
    return -1;
  pos -= n;
  memcpy(bytes + pos, b, n);
  return 0;
}
/* The stream adapter hands formatting to musl in the guest. Exercise its
 * format, mode and argument forwarding independently of the host FILE ABI. */
int __menios_format_wstream(void* f, const wchar_t* fmt, va_list ap, int scan) {
  (void)f;
  if (fmt[0] != '%' || fmt[1] != 'd' || fmt[2])
    return -1;
  if (scan) {
    *va_arg(ap, int*) = 42;
    return 1;
  }
  return va_arg(ap, int) == 42 ? 2 : -1;
}
void setUp(void) {
  pos = end = 0;
  orientation = error = 0;
  memset(&ctx, 0, sizeof(ctx));
}
void tearDown(void) {}
static void conversions(void) {
  char buf[20];
  wchar_t wide[8], wc;
  mbstate_t ps = {0};
  TEST_ASSERT_EQUAL_UINT(0, mbrtowc(&wc, NULL, 1, NULL));
  TEST_ASSERT_EQUAL_UINT((size_t)-2, mbrlen("", 0, NULL));
  TEST_ASSERT_EQUAL_UINT((size_t)-2, mbrtowc(&wc, "\xf0", 1, &ps));
  TEST_ASSERT_FALSE(mbsinit(&ps));
  TEST_ASSERT_EQUAL_UINT((size_t)-2, mbrtowc(&wc, "\x9f\x98", 2, &ps));
  TEST_ASSERT_EQUAL_UINT(1, mbrtowc(&wc, "\x80", 1, &ps));
  TEST_ASSERT_EQUAL_UINT(0x1f600, wc);
  TEST_ASSERT_TRUE(mbsinit(&ps));
  TEST_ASSERT_EQUAL_UINT((size_t)-1, mbrtowc(&wc, "\xff", 1, &ps));
  TEST_ASSERT_EQUAL_INT(EILSEQ, errno);
  TEST_ASSERT_EQUAL_INT('A', btowc('A'));
  TEST_ASSERT_EQUAL_UINT(WEOF, btowc(128));
  TEST_ASSERT_EQUAL_INT(EOF, wctob(128));
  TEST_ASSERT_EQUAL_INT('a', wctob('a'));
  TEST_ASSERT_EQUAL_INT(1, wcrtomb(NULL, L'X', &ps));
  TEST_ASSERT_EQUAL_INT(0, wctomb(NULL, 0));
  TEST_ASSERT_EQUAL_INT(2, wctomb(buf, L'é'));
  TEST_ASSERT_EQUAL_INT(2, mbtowc(&wc, buf, 2));
  TEST_ASSERT_EQUAL_INT(-1, mblen("\xc3", 1));
  TEST_ASSERT_EQUAL_INT(0, mblen(NULL, 0));
  const char* in = "aé";
  const wchar_t* src = L"aé";
  TEST_ASSERT_EQUAL_UINT(2, mbsrtowcs(NULL, &in, 0, NULL));
  TEST_ASSERT_EQUAL_UINT(2, mbstowcs(wide, in, 8));
  TEST_ASSERT_EQUAL_UINT((size_t)-1, mbstowcs(wide, NULL, 8));
  TEST_ASSERT_EQUAL_UINT((size_t)-1, mbstowcs(wide, "\xff", 8));
  TEST_ASSERT_EQUAL_UINT(3, wcsrtombs(NULL, &src, 0, NULL));
  TEST_ASSERT_EQUAL_UINT(1, wcsrtombs(buf, &src, 2, &ps));
  TEST_ASSERT_EQUAL_UINT(2, wcstombs(buf, src, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("é", buf);
  TEST_ASSERT_EQUAL_UINT((size_t)-1, wcstombs(buf, NULL, 8));
  TEST_ASSERT_EQUAL_UINT((size_t)-1, wcstombs(buf, L"\xd800", 8));
}
extern int* __menios_wide_errno_location(void);
static void stream_io(void) {
  wchar_t buf[12];
  int value = 0;
  TEST_ASSERT_EQUAL_PTR(&errno, __menios_wide_errno_location());
  TEST_ASSERT_EQUAL_INT(0, fputws(L"é\n", stdout));
  TEST_ASSERT_EQUAL_INT('X', putwchar('X'));
  TEST_ASSERT_EQUAL_INT('Y', putwc('Y', stdout));
  TEST_ASSERT_EQUAL_PTR(buf, fgetws(buf, 12, stdin));
  TEST_ASSERT_EQUAL_UINT(L'é', buf[0]);
  TEST_ASSERT_EQUAL_INT('X', getwchar());
  TEST_ASSERT_EQUAL_INT('X', ungetwc('X', stdin));
  TEST_ASSERT_EQUAL_INT('X', getwc(stdin));
  TEST_ASSERT_EQUAL_PTR(buf, fgetws(buf, 12, stdin));
  TEST_ASSERT_NULL(fgetws(buf, 12, stdin));
  TEST_ASSERT_NULL(fgetws(buf, 0, stdin));
  TEST_ASSERT_EQUAL_UINT(WEOF, ungetwc(WEOF, stdin));
  TEST_ASSERT_EQUAL_UINT(WEOF, fputwc(0xd800, stdout));
  TEST_ASSERT_TRUE(error);
  error = 0;
  bytes[end++] = 0xc3;
  TEST_ASSERT_EQUAL_UINT(WEOF, fgetwc(stdin));
  TEST_ASSERT_TRUE(error);
  TEST_ASSERT_EQUAL_INT(2, fwprintf(stdout, L"%d", 42));
  TEST_ASSERT_EQUAL_INT(2, wprintf(L"%d", 42));
  TEST_ASSERT_EQUAL_INT(1, fwscanf(stdin, L"%d", &value));
  TEST_ASSERT_EQUAL_INT(1, wscanf(L"%d", &value));
  TEST_ASSERT_EQUAL_INT(42, value);
  TEST_ASSERT_EQUAL_INT(2, swprintf(buf, 12, L"%d", 42));
  TEST_ASSERT_EQUAL_INT(1, swscanf(buf, L"%d", &value));
  orientation = -1;
  TEST_ASSERT_EQUAL_UINT(WEOF, fputwc('X', stdout));
  TEST_ASSERT_EQUAL_INT(-1, fputws(L"X", stdout));
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(conversions);
  RUN_TEST(stream_io);
  return UNITY_END();
}
