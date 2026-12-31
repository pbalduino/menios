#ifndef MENIOS_PTHREAD_INTERNAL_H
#define MENIOS_PTHREAD_INTERNAL_H
#include <pthread.h>
#include <menios/rtld.h>
#include <locale.h>

#include <wchar.h>

struct pthread_value {
  pthread_key_t key;
  void* value;
};

struct pthread_context {
  struct pthread_context* self; // x86-64 FS:0
  struct __menios_cleanup* cleanup;
  struct pthread_value* values;
  int error;
  locale_t locale;
  struct lconv conventions;
  char locale_query[6 * 16];
  struct tm time_result;
  char time_string[26];
  char* tokenizer;
  char* environment_value;
  size_t environment_capacity;
  mbstate_t mbrtowc_state, mbrlen_state, mbsrtowcs_state;
  char dl_error[MENIOS_DL_ERROR];
  int dl_pending;
};

struct pthread_context* __menios_pthread_context(void);
void __menios_pthread_destroy_values(struct pthread_context* ctx);
#endif
