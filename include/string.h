#ifndef INCLUDE_STRING_H
#define INCLUDE_STRING_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <locale.h>
#include <types.h>
#include <strings.h>

void*	memcpy(void *dst, const void *src, size_t len);
void memzero(void * s, uint64_t n);
void*	memset(void *dst, int32_t c, size_t len);
void*	memsetl(void *dst, int64_t c, size_t len);
void*	memmove(void *dst, const void *src, size_t len);
int	memcmp(const void *s1, const void *s2, size_t len);
void* memchr(const void *s, int c, size_t len);
void*	memfind(const void *s, int32_t c, size_t len);

// Decoders return 0 on success, -1 for malformed UTF-8, -2 for a short span.
int utf8_decode_n(const char* s, size_t len, uint32_t* scalar, size_t* used);
int utf8_decode(const char* nul_terminated, uint32_t* scalar, size_t* used);
size_t utf8_encode(uint32_t scalar, char* out); // Up to four bytes, zero on error.
size_t utf8_strlen(const char* s); // Scalar count or (size_t)-1 on error.
bool utf8_validate(const char* s, size_t len);

size_t strlen(const char *s);

void strrev(char str[], int32_t length);

size_t strnlen(const char *s, size_t size);
char*	strcpy(char *dst, const char *src);
char*	strncpy(char *dst, const char *src, size_t size);

char*	strcat(char *dst, const char *src);
char*	strncat(char *dst, const char *src, size_t size);

size_t strlcpy(char *dst, const char *src, size_t size);
int32_t	strcmp(const char *s1, const char *s2);
int32_t	strncmp(const char *s1, const char *s2, size_t size);
char* strchr(const char *s, int c);
char*	strfind(const char *s, char c);
char *strstr (const char *str_1, const char *str_2);
char* strrchr(const char* s, int c);
char* strpbrk(const char* s, const char* accept);
size_t strspn(const char* s, const char* accept);
size_t strcspn(const char* s, const char* reject);
size_t strxfrm(char *dest, const char *src, size_t capacity);
size_t strxfrm_l(char *dest, const char *src, size_t capacity, locale_t loc);
int strcoll_l(const char* s1, const char* s2, locale_t locale);
int strcoll(const char* s1, const char* s2);
char* strerror(int errnum);
int strerror_r(int error, char* buf, size_t size);
char* strtok(char* str, const char* delimiters);
char* strtok_r(char* str, const char* delimiters, char** next);
#ifndef MENIOS_KERNEL
char* strdup(const char* s);
char* strndup(const char* s, size_t n);
int   strcasecmp(const char* s1, const char* s2);
int   strncasecmp(const char* s1, const char* s2, size_t n);
#endif

#ifdef __cplusplus
}
#endif

#endif
