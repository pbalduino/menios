#ifndef MENIOS_UNICODE_H
#define MENIOS_UNICODE_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Byte lengths exclude NUL. NULL output queries size. Errors (including
 * insufficient capacity) return (size_t)-1 and leave the output untouched.
 * Input and output must be disjoint. Case conversion uses simple mappings. */
size_t unicode_normalize_nfc(const char *input, char *output, size_t capacity);
size_t unicode_normalize_nfd(const char *input, char *output, size_t capacity);
size_t unicode_to_upper(const char *input, char *output, size_t capacity);
size_t unicode_to_lower(const char *input, char *output, size_t capacity);
size_t unicode_to_title(const char *input, char *output, size_t capacity);
/* Locale-neutral ordering: folded base letters, accents, then case.
 * Returns zero on success; negative on invalid input or allocation failure. */
int unicode_compare(const char *left, const char *right, bool ignore_case, int *order);
int unicode_width(uint32_t scalar);
int unicode_combining_class(uint32_t scalar);
bool unicode_is_alpha(uint32_t scalar);
bool unicode_is_numeric(uint32_t scalar);
uint32_t unicode_compose_pair(uint32_t base, uint32_t mark);
#endif
