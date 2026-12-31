#include <dlfcn.h>
#include <menios/pthread_internal.h>
#include <string.h>

extern const struct menios_rtld* __menios_rtld;
extern void* __tls_get_addr(const struct menios_tls_index*);

static char* error_buffer(void) {
  struct pthread_context* ctx = __menios_pthread_context();
  ctx->dl_pending = 1;
  ctx->dl_error[0] = 0;
  if(!__menios_rtld) { strcpy(ctx->dl_error,"static executable has no runtime loader"); }
  return ctx->dl_error;
}

void* dlopen(const char* name, int flags) {
  char* error = error_buffer();
  return __menios_rtld ? __menios_rtld->open(name, flags, error) : NULL;
}

void* dlsym(void* handle, const char* name) {
  char* error = error_buffer();
  return __menios_rtld ? __menios_rtld->symbol(handle, name, error, __tls_get_addr) : NULL;
}

int dlclose(void* handle) {
  char* error = error_buffer();
  return __menios_rtld ? __menios_rtld->close(handle, error) : -1;
}

char* dlerror(void) {
  struct pthread_context* ctx = __menios_pthread_context();
  int pending = ctx->dl_pending;
  ctx->dl_pending = 0;
  return pending && ctx->dl_error[0] ? ctx->dl_error : NULL;
}
