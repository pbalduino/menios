/* Compiled with musl's private headers. Each temporary FILE belongs to the
 * current call. The SDK owns locking, descriptor buffering and orientation. */
#include "stdio_impl.h"
#include <errno.h>
#include <stdarg.h>
#include <limits.h>
#include <string.h>
#include <wchar.h>
#include <stdlib.h>

extern size_t __menios_wide_read(void *, unsigned char *, size_t);
extern size_t __menios_wide_write(void *, const unsigned char *, size_t);
extern int __menios_wide_unread(void *, const unsigned char *, size_t);
extern int __menios_wide_error(void *);
extern void __menios_wide_encoding_error(void *);

/* These stack streams have no process-exit flush list. */
void __stdio_exit_needed(void) {}

int __lockfile(FILE *f) { (void)f; return 0; }
void __unlockfile(FILE *f) { (void)f; }
int fwide(FILE *f, int mode) { (void)f; (void)mode; return 1; }

wint_t getwc(FILE *f)
{
    mbstate_t state = {0};
    wchar_t wc;
    for (;;) {
        int c = getc_unlocked(f);
        if (c == EOF && mbsinit(&state)) return WEOF;
        char b = c;
        size_t n = mbrtowc(&wc, &b, 1, &state);
        if (c == EOF || n == (size_t)-1) {
            errno = EILSEQ;
            f->flags |= F_ERR;
            return WEOF;
        }
        if (n != (size_t)-2) return wc;
    }
}

wint_t ungetwc(wint_t wc, FILE *f)
{
    if (wc == WEOF) return WEOF;
    char bytes[MB_LEN_MAX];
    int n = wctomb(bytes, wc);
    if (n < 0 || !f->rpos || f->rpos - (f->buf - UNGET) < n) return WEOF;
    memcpy(f->rpos -= n, bytes, n);
    f->flags &= ~F_EOF;
    return wc;
}

wint_t fputwc(wchar_t wc, FILE *f)
{
    char bytes[MB_LEN_MAX];
    int n = wctomb(bytes, wc);
    if (n < 0 || __fwritex((unsigned char *)bytes, n, f) != (size_t)n) {
        f->flags |= F_ERR;
        return WEOF;
    }
    return wc;
}

static size_t read_byte(FILE *f, unsigned char *out, size_t n)
{
    size_t got = __menios_wide_read(f->cookie, out, n);
    if (got) {
        f->buf[0] = *out;
        f->rpos = f->rend = f->buf + 1;
    } else f->flags |= __menios_wide_error(f->cookie) ? F_ERR : F_EOF;
    return got;
}

static size_t write_bytes(FILE *f, const unsigned char *s, size_t n)
{
    size_t pending = f->wpos - f->wbase;
    if ((pending && __menios_wide_write(f->cookie, f->wbase, pending) != pending) ||
        (n && __menios_wide_write(f->cookie, s, n) != n)) {
        f->flags |= F_ERR;
        return 0;
    }
    f->wbase = f->wpos = f->buf;
    f->wend = f->buf + f->buf_size;
    return n;
}

int __menios_format_wstream(void *cookie, const wchar_t *fmt, va_list args, int input)
{
    unsigned char buf[UNGET + 128];
    FILE f = { .buf = buf + UNGET, .cookie = cookie, .lbf = -1, .lock = -1,
               .read = read_byte, .write = write_bytes, .buf_size = input ? 1 : 128 };
    if (input) {
        int ret = vfwscanf(&f, fmt, args);
        if (ferror(&f) && errno == EILSEQ) __menios_wide_encoding_error(cookie);
        if (f.rpos != f.rend && __menios_wide_unread(cookie, f.rpos, f.rend - f.rpos) < 0)
            return EOF;
        return ret;
    }
    int ret = vfwprintf(&f, fmt, args);
    if (ferror(&f) && errno == EILSEQ) __menios_wide_encoding_error(cookie);
    if (!ferror(&f) && f.wpos != f.wbase) write_bytes(&f, NULL, 0);
    return ferror(&f) ? -1 : ret;
}

/* Narrow stdio uses the same floating-point conversion as wide stdio. */
int __menios_fp_snprintf(char *out, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, size, fmt, ap);
    va_end(ap);
    return n;
}
