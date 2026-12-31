#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

double combine(long a,long b,long c,long d,long e,long f,
               double g,double h,double i,double j,double k,double l,double m,double n) {
  return a+2*b+3*c+4*d+5*e+6*f + g+2*h+3*i+4*j+5*k+6*l+7*m+8*n;
}
static uint64_t now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC_RAW,&ts);
  return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
static double (*call)(void);
static pthread_barrier_t ready;
static void* first_call(void* ignored) {
  (void)ignored;
  pthread_barrier_wait(&ready);
  return (void*)(uintptr_t)(call()!=295.);
}
int main(void) {
  for(int mode=RTLD_LAZY;mode<=RTLD_NOW;++mode) {
    uint64_t start=now();
    void* handle=dlopen("lazy.so",mode);
    uint64_t loaded=now();
    if(!handle || !(call=dlsym(handle,"lazy_call"))) { printf("BIND %s\n",dlerror()); return 1; }
    uint64_t first=now();
    if(call()!=295.) { return 2; }
    uint64_t bound=now();
    for(unsigned i=0;i<1000;++i) { if(call()!=295.) { return 3; } }
    printf("BIND_NS %s open=%llu first=%llu repeated1000=%llu\n",mode==RTLD_LAZY?"lazy":"now",
           (unsigned long long)(loaded-start),(unsigned long long)(bound-first),(unsigned long long)(now()-bound));
    if(dlclose(handle)) { return 4; }
  }
  void* h=dlopen("missing-plt.so",RTLD_NOW);
  if(h || !dlerror()) { return 5; }
  h=dlopen("missing-plt.so",RTLD_LAZY);
  if(!h || !(call=dlsym(h,"lazy_call"))) { return 6; }
  if(dlopen("missing-plt.so",RTLD_NOW) || !dlerror()) { return 11; }
  if(pthread_barrier_init(&ready,NULL,2)) { return 7; }
  pthread_t worker;
  if(pthread_create(&worker,NULL,first_call,NULL) || first_call(NULL)) { return 8; }
  void* result;
  if(pthread_join(worker,&result) || result) { return 9; }
  pid_t child=fork();
  if(child==0) {
    void (*missing)(void)=dlsym(h,"trigger_missing");
    if(missing) { missing(); }
    _exit(1);
  }
  int status;
  if(child<0 || waitpid(child,&status,0)!=child || !WIFEXITED(status) || WEXITSTATUS(status)!=127 || dlclose(h)) { return 10; }
  puts("DYNAMIC_BIND_OK");
  return 0;
}
