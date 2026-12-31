#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

extern int sdk_version(void);
static __thread volatile int number = 11;
static void* worker(void* unused) {
  (void)unused;
  int v = sdk_version();
  return (void*)(long)(v == 2 && errno == ERANGE && number++ == 11);
}
int main(void) {
  volatile double input = 9;
  void* p = malloc(37);
  if(!p || !getenv("PATH") || sqrt(input) != 3 || sdk_version() != 2 || errno != ERANGE) { return 1; }
  free(p);
  pthread_t t;
  void* result;
  number = 44;
  if(pthread_create(&t,NULL,worker,NULL) || pthread_join(t,&result) || !result ||
     number != 44 || sdk_version() != 3) { return 2; }
  printf("DYNAMIC_SDK_OK\n");
  return 0;
}
