#ifndef MENIOS_DLFCN_H
#define MENIOS_DLFCN_H
#ifdef MENIOS_HOST_TEST
#include_next <dlfcn.h>
#else
#ifdef __cplusplus
extern "C" {
#endif
#define RTLD_LAZY   1
#define RTLD_NOW    2
#define RTLD_LOCAL  0
#define RTLD_GLOBAL 0x100
void* dlopen(const char* name, int flags);
void* dlsym(void* handle, const char* name);
int dlclose(void* handle);
char* dlerror(void);
#ifdef __cplusplus
}
#endif
#endif

#endif
