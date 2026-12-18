/* Exercise the installed SDK library and cancel a real CLI transfer in QEMU. */
#include <sys/select.h>
#include <curl/curl.h>
#include <arpa/inet.h>
#include <menios/resolver.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static size_t consume(char* data, size_t size, size_t count, void* arg) {
  (void)data;
  size_t bytes = size * count;
  *(size_t*)arg += bytes;
  return bytes;
}

int main(int argc, char** argv) {
  if(argc != 4) { return 1; }
  struct sockaddr_in resolver = {.sin_family=AF_INET, .sin_port=htons(atoi(argv[1]))};
  if(inet_pton(AF_INET,"10.0.2.2",&resolver.sin_addr)!=1 ||
     menios_resolver_configure(&resolver,1) || curl_global_init(CURL_GLOBAL_DEFAULT)) { return 1; }
  CURL* handle = curl_easy_init();
  size_t bytes = 0;
  if(!handle || curl_easy_setopt(handle,CURLOPT_URL,argv[2]) ||
     curl_easy_setopt(handle,CURLOPT_TIMEOUT,5L) ||
     curl_easy_setopt(handle,CURLOPT_WRITEFUNCTION,consume) ||
     curl_easy_setopt(handle,CURLOPT_WRITEDATA,&bytes)) { return 1; }
  int ok = 1;
  for(int i=0; ok && i<20; ++i) {
    long connects=-1;
    bytes=0;
    ok = curl_easy_perform(handle)==CURLE_OK && bytes==7 &&
         curl_easy_getinfo(handle,CURLINFO_NUM_CONNECTS,&connects)==CURLE_OK && connects==(i==0);
  }
  if(curl_easy_setopt(handle,CURLOPT_URL,"http://missing.test/") ||
     curl_easy_perform(handle)!=CURLE_COULDNT_RESOLVE_HOST) { ok=0; }
  curl_easy_cleanup(handle);
  curl_global_cleanup();
  if(!ok) { fputs("curl_check: repeated HTTP or DNS failure\n",stderr); return 1; }
  pid_t pid=fork();
  if(pid==0) {
    char* args[]={"curl","-sS","--max-time","15",argv[3],NULL};
    execv("/bin/curl",args); _exit(127);
  }
  if(pid<0) { return 1; }
  sleep(1);
  if(kill(pid,SIGINT)) { return 1; }
  int status;
  while(waitpid(pid,&status,0)<0) { if(errno!=EINTR) { return 1; } }
  return !(WIFSIGNALED(status) && WTERMSIG(status)==SIGINT);
}
