/* Exercise the installed SDK library and cancel a real CLI transfer in QEMU. */
#include <sys/select.h>
#include <curl/curl.h>
#include <arpa/inet.h>
#include <menios/resolver.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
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

/* Abort only after the server has begun delivering application data. */
static int cancel_download(void *arg, curl_off_t total, curl_off_t received,
                           curl_off_t upload_total, curl_off_t uploaded) {
  (void)arg; (void)total; (void)upload_total; (void)uploaded;
  return received > 0;
}

static int check_https(const char *mapping, const char *url, int expected) {
  if(curl_global_init(CURL_GLOBAL_DEFAULT)) return 1;
  CURL *easy = curl_easy_init();
  struct curl_slist *hosts = curl_slist_append(NULL, mapping);
  size_t bytes = 0;
  int ok = easy && hosts &&
           !curl_easy_setopt(easy, CURLOPT_RESOLVE, hosts) &&
           !curl_easy_setopt(easy, CURLOPT_URL, url) &&
           !curl_easy_setopt(easy, CURLOPT_TIMEOUT, 12L) &&
           !curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, consume) &&
           !curl_easy_setopt(easy, CURLOPT_WRITEDATA, &bytes);
  if(ok && expected == CURLE_ABORTED_BY_CALLBACK)
    ok = !curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L) &&
         !curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, cancel_download);
  if(ok) {
    CURLcode result = curl_easy_perform(easy);
    ok = (int)result == expected;
    if(expected == CURLE_OK) ok = ok && bytes == 7;
    if(expected == CURLE_PEER_FAILED_VERIFICATION) ok = ok && !bytes;
    printf("HTTPS easy expected=%d actual=%d bytes=%lu\n", expected, (int)result, (unsigned long)bytes);
  }
  curl_easy_cleanup(easy);
  curl_slist_free_all(hosts);
  curl_global_cleanup();
  return !ok;
}

int main(int argc, char** argv) {
  if(argc == 2 && !strcmp(argv[1], "unseeded"))
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_FAILED_INIT ? 0 : 1;
  if(argc == 5 && !strcmp(argv[1], "https"))
    return check_https(argv[2], argv[3], atoi(argv[4]));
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
  size_t first_memory = 0, memory = 0;
  int first_fd = -1;
  for(int i=0; ok && i<20; ++i) {
    long connects=-1;
    bytes=0;
    ok = curl_easy_perform(handle)==CURLE_OK && bytes==7 &&
         curl_easy_getinfo(handle,CURLINFO_NUM_CONNECTS,&connects)==CURLE_OK && connects==(i==0);
    menios_malloc_stats_t usage;
    if(menios_malloc_stats(&usage)) { return 1; }
    memory = usage.arena_payload_bytes + usage.direct_bytes;
    int fd = open("/dev/null", O_RDONLY);
    if(fd < 0) { return 1; }
    close(fd);
    if(!i) { first_memory = memory; first_fd = fd; }
    else if(memory > first_memory || fd != first_fd) { ok = 0; }
  }
  printf("CURL_RESOURCES heap_reserved=%lu fd=%d transfers=20\n", (unsigned long)memory, first_fd);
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
