#ifndef MENIOS_LOCALE_INTERNAL_H
#define MENIOS_LOCALE_INTERNAL_H
#include <locale.h>
enum locale_id { LOCALE_C, LOCALE_EN_US, LOCALE_ES_ES, LOCALE_PT_BR };
enum locale_id __menios_locale_id(locale_t selection, int category);
const char *__menios_error_translation(int number);
void __menios_lconv(locale_t loc, struct lconv *out);
const char *__menios_locale_alias(const char *name);
const char *__menios_locale_name(int category);
#endif
