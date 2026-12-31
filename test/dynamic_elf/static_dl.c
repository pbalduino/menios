#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
int main(void) {
  if(dlopen(NULL,RTLD_NOW)) { return 1; }
  char* error=dlerror();
  if(!error || !strstr(error,"static") || dlerror()) { return 2; }
  puts("STATIC_DL_OK");
  return 0;
}
