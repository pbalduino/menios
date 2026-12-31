#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static void* nested;
int plugin_ready(void) {
  nested=dlopen("diamond.so",RTLD_NOW);
  return nested && dlsym(nested,"leaf") ? 7 : -1;
}
static int release_nested(void) {
  void* right=dlopen("libldright.so",RTLD_NOW);
  if(!right || dlclose(nested)) { return 0; }
  void (*leaf)(void)=dlsym(right,"leaf");
  if(!leaf || dlsym(right,"left") || !dlerror()) { return 0; }
  leaf();
  return !dlclose(right);
}

static pthread_barrier_t barrier;
static int* (*address)(void);
static void* tls_worker(void* wait) {
  if(wait) { pthread_barrier_wait(&barrier); }
  for(unsigned i=0;i<16;++i) {
    void* handle=dlopen("tls-plugin.so",RTLD_NOW);
    if(!handle || dlsym(handle,"plugin_address")!=(void*)address || dlclose(handle)) { return (void*)1; }
  }
  int* value = address();
  if(*value != 31) { return (void*)1; }
  *value = 44;
  return address()==value && *value==44 && !dlerror() ? NULL : (void*)1;
}

int main(void) {
  void* root=dlopen(NULL,RTLD_NOW);
  if(!root || !dlsym(root,"plugin_ready") || dlerror()) { return 1; }
  for(unsigned i=0;i<40;++i) {
    if(dlopen("bad-plugin.so",RTLD_NOW) || !dlerror() || dlerror()) { return 2; }
    if(dlopen("bad-tls.so",RTLD_NOW) || !dlerror()) { return 17; }
  }
  if(dlopen("absent.so",RTLD_NOW) || !dlerror()) { return 3; }
  void* lib=dlopen("plugin.so",RTLD_NOW);
  if(!lib) { printf("PLUGIN_OPEN %s\n",dlerror()); return 4; }
  int* data=dlsym(lib,"plugin_state");
  int (*call)(int)=dlsym(lib,"plugin_call");
  if(!release_nested() || !data || !call || *data!=7 || call(3)!=10 || *data!=8) { return 5; }
  if(dlsym(lib,"zero_export") || dlerror()) { return 16; }
  if(dlsym(root,"plugin_state") || !dlerror()) { return 6; }
  void* again=dlopen("/lib/plugin.so",RTLD_NOW|RTLD_GLOBAL);
  if(again!=lib || dlsym(root,"plugin_state")!=data || dlclose(again) || *data!=8 || dlclose(lib)) { return 7; }
  if(dlsym(lib,"plugin_call") || !dlerror() || dlclose(lib)!=-1 || !dlerror()) { return 8; }
  again=dlopen("plugin.so",RTLD_NOW);
  if(!again || !release_nested() || again==lib || *(int*)dlsym(again,"plugin_state")!=7 || dlclose(again)) { return 9; }
  pthread_t before,after;
  if(pthread_barrier_init(&barrier,NULL,2) || pthread_create(&before,NULL,tls_worker,&barrier)) { return 10; }
  lib=dlopen("tls-plugin.so",RTLD_NOW);
  if(!lib || !(address=dlsym(lib,"plugin_address")) || dlsym(lib,"plugin_tls")!=address()) { return 11; }
  *address()=91;
  pthread_barrier_wait(&barrier);
  if(pthread_create(&after,NULL,tls_worker,NULL)) { return 12; }
  void* result;
  if(dlsym(lib,"absent") || pthread_join(before,&result) || result ||
     pthread_join(after,&result) || result || !dlerror() || *address()!=91) { return 13; }
  if(dlclose(lib) || !(again=dlopen("tls-plugin.so",RTLD_NOW)) || *(int*)dlsym(again,"plugin_tls")!=91) { return 14; }
  puts("DYNAMIC_PLUGIN_OK");
  return 0;
}
