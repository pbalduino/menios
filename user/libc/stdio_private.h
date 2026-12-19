#ifndef MENIOS_STDIO_PRIVATE_H
#define MENIOS_STDIO_PRIVATE_H
#include <menios/stdio_internal.h>
#include <stdio.h>
#include <pthread.h>

void __menios_stream_enter(struct __menios_cleanup*, FILE*);
void __menios_stream_leave(struct __menios_cleanup*);
size_t __menios_wide_read(void*, unsigned char*, size_t);
size_t __menios_wide_write(void*, const unsigned char*, size_t);
int __menios_wide_unread(void*, const unsigned char*, size_t);
int __menios_wide_error(void*);
void __menios_wide_encoding_error(void*);
int __menios_format_wstream(void*, const wchar_t*, va_list, int);
#define STREAM_GUARD(file) \
  struct __menios_cleanup guard __attribute__((cleanup(__menios_stream_leave))) = {0}; \
  __menios_stream_enter(&guard, file)

#endif
