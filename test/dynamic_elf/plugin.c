#include <dlfcn.h>
#include <unistd.h>

int plugin_state;
#ifdef BAD_IMPORT
extern int unavailable(void);
int call_import(void) { return unavailable(); }
#endif
#ifdef TLS_PLUGIN
__thread int plugin_tls = 31;
int* plugin_address(void) { return &plugin_tls; }
#else
__attribute__((constructor)) static void init(void) {
  void* root = dlopen(NULL,RTLD_NOW);
  int (*ready)(void) = dlsym(root,"plugin_ready");
  plugin_state = ready ? ready() : -1;
}
__attribute__((destructor)) static void fini(void) { write(1,"PLUGIN_FINI\n",12); }
int plugin_call(int value) { return value + plugin_state++; }
#endif
