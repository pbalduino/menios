#include <netdb.h>
#include <menios/resolver.h>
#include <menios/net.h>
#include <arpa/inet.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "dns_wire.h"
#include <menios/libc_lock.h>

#define DNS_SERVERS 12
#define DNS_CACHE 16
#define DNS_DEADLINE_MS 6000
static atomic_flag resolver_lock = ATOMIC_FLAG_INIT;
static uint64_t cache_generation = 1;
typedef struct {
  struct sockaddr_in address;
  uint32_t source, interface, origin;
} dns_server_t;
static struct sockaddr_in manual_servers[3];
static unsigned manual_count;
static dns_server_t previous_servers[DNS_SERVERS];
static unsigned previous_count, cache_next;
static struct {
  char name[DNS_NAME_MAX];
  unsigned type;
  uint64_t expires;
  dns_answer_t answer;
} dns_cache[DNS_CACHE];
static uint64_t dns_now(void) {
  struct timespec time;
  if(clock_gettime(CLOCK_MONOTONIC, &time)) { return UINT64_MAX; }
  return (uint64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}
static void flush_locked(void) {
  memset(dns_cache, 0, sizeof(dns_cache));
  cache_next = 0;
  cache_generation++;
}
void menios_resolver_flush(void) {
  libc_lock(&resolver_lock);
  flush_locked();
  libc_unlock(&resolver_lock);
}
int menios_resolver_configure(const struct sockaddr_in* servers, size_t count) {
  if(count > 3 || (count && !servers)) { errno = EINVAL; return -1; }
  struct sockaddr_in checked[3] = {{0}};
  for(size_t i = 0; i < count; i++) {
    uint32_t address = ntohl(servers[i].sin_addr.s_addr);
    if(servers[i].sin_family != AF_INET || !(address >> 24) || (address >> 24) >= 224 ||
       ((address >> 24) == 127 && address != 0x7f000001)) {
      errno = EINVAL; return -1;
    }
    checked[i].sin_family = AF_INET; checked[i].sin_addr = servers[i].sin_addr;
    checked[i].sin_port = servers[i].sin_port ? servers[i].sin_port : htons(53);
  }
  libc_lock(&resolver_lock);
  memcpy(manual_servers, checked, sizeof(checked)); manual_count = count;
  flush_locked();
  libc_unlock(&resolver_lock);
  return 0;
}
static unsigned dns_servers(dns_server_t servers[DNS_SERVERS], uint64_t* generation) {
  memset(servers, 0, sizeof(dns_server_t) * DNS_SERVERS); unsigned count = 0;
  libc_lock(&resolver_lock);
  *generation = cache_generation;
  if(manual_count) {
    for(unsigned i = 0; i < manual_count; i++) { servers[count++].address = manual_servers[i]; }
  } else {
    libc_unlock(&resolver_lock);
    int fd = open("/dev/netctl", O_RDONLY);
    if(fd >= 0) {
      for(unsigned i = 0; i < NET_POLICY_INTERFACES; i++) {
        net_dns_t dns = {.interface=i}; net_config_t config = {.interface=i};
        if(ioctl(fd, NET_DNS_GET, &dns) || ioctl(fd, NET_CONFIG_GET, &config) || !config.address) { continue; }
        for(unsigned j = 0; j < dns.count && j < 3 && count < DNS_SERVERS; j++) {
          dns_server_t* server = &servers[count++];
          server->address = (struct sockaddr_in){.sin_family=AF_INET,.sin_port=htons(53),
            .sin_addr={htonl(dns.addresses[j])}};
          server->source = htonl(config.address); server->interface = i + 1; server->origin = dns.source;
        }
      }
      close(fd);
    }
    libc_lock(&resolver_lock);
    if(*generation != cache_generation) {
      *generation = 0;
      libc_unlock(&resolver_lock);
      return count;
    }
  }
  // Includes source/interface and policy origin: lease loss, static override or
  // interface changes cannot reuse records from the previous server context.
  if(count != previous_count || memcmp(servers, previous_servers, sizeof(previous_servers))) {
    flush_locked(); memcpy(previous_servers, servers, sizeof(previous_servers)); previous_count = count;
  }
  *generation = cache_generation;
  libc_unlock(&resolver_lock);
  return count;
}
static int dns_pause(uint64_t deadline) {
  uint64_t now = dns_now();
  if(now == UINT64_MAX) { return EAI_SYSTEM; }
  if(now >= deadline) { return EAI_AGAIN; }
  struct timespec delay = {.tv_nsec=5000000};
  if(nanosleep(&delay, NULL)) { return EAI_SYSTEM; }
  return 0;
}
static int dns_socket(const dns_server_t* server, bool tcp) {
  int fd = socket(AF_INET, (tcp ? SOCK_STREAM : SOCK_DGRAM) | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if(fd < 0) { return -1; }
  if(server->source) {
    struct sockaddr_in local = {.sin_family=AF_INET,.sin_addr={server->source}};
    if(bind(fd, (void*)&local, sizeof(local))) { goto fail; }
    if(!tcp) {
      int index = server->interface;
      if(setsockopt(fd, SOL_SOCKET, SO_BINDTOIFINDEX, &index, sizeof(index))) { goto fail; }
    }
  }
  if(connect(fd, (const void*)&server->address, sizeof(server->address)) && (!tcp || errno != EINPROGRESS)) {
    goto fail;
  }
  return fd;
fail: {
    int saved = errno; close(fd); errno = saved; return -1;
  }
}
static int dns_io(int fd, void* buffer, size_t size, bool receive, uint64_t deadline) {
  uint8_t* bytes = buffer;
  while(size) {
    uint64_t now = dns_now();
    if(now == UINT64_MAX) { return EAI_SYSTEM; }
    if(now >= deadline) { return EAI_AGAIN; }
    ssize_t n = receive ? recv(fd, bytes, size, MSG_DONTWAIT) : send(fd, bytes, size, MSG_DONTWAIT | MSG_NOSIGNAL);
    if(n > 0) { bytes += n; size -= n; continue; }
    if(!n) { return EAI_FAIL; }
    if(errno != EAGAIN && errno != EINPROGRESS) { return errno == EINTR ? EAI_SYSTEM : EAI_AGAIN; }
    int rc = dns_pause(deadline); if(rc) { return rc; }
  }
  return 0;
}
static int dns_tcp(const dns_server_t* server, const uint8_t* query, size_t query_size, uint16_t id,
                    const char* name, unsigned type, uint64_t deadline, dns_answer_t* answer) {
  int fd = dns_socket(server, true);
  if(fd < 0) { return errno == EINTR ? EAI_SYSTEM : EAI_AGAIN; }
  int rc;
  for(;;) {
    struct sockaddr_in peer; socklen_t length = sizeof(peer);
    if(!getpeername(fd, (void*)&peer, &length)) { break; }
    int error = 0; length = sizeof(error);
    if(getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) || error) { rc = EAI_AGAIN; goto done; }
    rc = dns_pause(deadline); if(rc) { goto done; }
  }
  uint8_t header[2] = {query_size >> 8, query_size};
  rc = dns_io(fd, header, 2, false, deadline); if(rc) { goto done; }
  rc = dns_io(fd, (void*)query, query_size, false, deadline); if(rc) { goto done; }
  rc = dns_io(fd, header, 2, true, deadline); if(rc) { goto done; }
  size_t size = ((unsigned)header[0] << 8) | header[1];
  if(size < 12 || size > DNS_PACKET_MAX) { rc = EAI_FAIL; goto done; }
  uint8_t* packet = malloc(size);
  if(!packet) { rc = EAI_MEMORY; goto done; }
  rc = dns_io(fd, packet, size, true, deadline);
  if(!rc) { rc = dns_parse(packet, size, id, name, type, answer); }
  free(packet);
  if(rc == DNS_TRUNCATED || rc == DNS_IGNORE) { rc = EAI_FAIL; }
done:
  close(fd); return rc;
}
static int dns_exchange(const dns_server_t* server, const char* name, unsigned type,
                         uint64_t deadline, dns_answer_t* answer) {
  uint8_t query[272], packet[512];
  static uint32_t random = 0xa5366b4d;
  struct timespec time;
  if(clock_gettime(CLOCK_MONOTONIC, &time)) { return EAI_SYSTEM; }
  uint32_t salt = (uint32_t)time.tv_nsec ^ (uint32_t)getpid();
  libc_lock(&resolver_lock);
  random ^= salt;
  random ^= random << 13; random ^= random >> 17; random ^= random << 5;
  uint16_t id = random ^ (random >> 16);
  libc_unlock(&resolver_lock);
  int size = dns_query(query, sizeof(query), id, name, type);
  if(size < 0) { return size; }
  int fd = dns_socket(server, false);
  if(fd < 0) { return errno == EINTR ? EAI_SYSTEM : EAI_AGAIN; }
  int rc = EAI_AGAIN;
  for(;;) {
    ssize_t n = send(fd, query, size, MSG_DONTWAIT | MSG_NOSIGNAL);
    if(n == size) { break; }
    if(n >= 0 || errno != EAGAIN) { rc = errno == EINTR ? EAI_SYSTEM : EAI_AGAIN; goto done; }
    rc = dns_pause(deadline); if(rc) { goto done; }
  }
  // A hostile/misconfigured peer cannot keep the caller spinning forever.
  for(unsigned received = 0; received < 32;) {
    struct sockaddr_in source = {0}; socklen_t length = sizeof(source);
    ssize_t n = recvfrom(fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_TRUNC, (void*)&source, &length);
    if(n < 0) {
      if(errno != EAGAIN) { rc = errno == EINTR ? EAI_SYSTEM : EAI_AGAIN; goto done; }
    } else {
      received++;
      if(length == sizeof(source) && source.sin_family == AF_INET && source.sin_port == server->address.sin_port &&
         source.sin_addr.s_addr == server->address.sin_addr.s_addr) {
        size_t stored = (size_t)n > sizeof(packet) ? sizeof(packet) : (size_t)n;
        rc = dns_parse(packet, stored, id, name, type, answer);
        if(rc == DNS_TRUNCATED) {
          close(fd); return dns_tcp(server, query, size, id, name, type, deadline, answer);
        }
        if((size_t)n > sizeof(packet)) { rc = EAI_FAIL; }
        if(rc != DNS_IGNORE) { goto done; }
      }
    }
    rc = dns_pause(deadline); if(rc) { goto done; }
  }
  rc = EAI_AGAIN;
done:
  close(fd); return rc;
}
static int dns_resolve(const char* input, unsigned type, dns_answer_t* answer) {
  char original[DNS_NAME_MAX], name[DNS_NAME_MAX];
  int rc = dns_normalize(input, original); if(rc) { return rc; }
  strcpy(name, original);
  dns_server_t servers[DNS_SERVERS]; uint64_t generation;
  unsigned count = dns_servers(servers, &generation);
  if(!count) { return EAI_AGAIN; }
  uint64_t start = dns_now(); if(start == UINT64_MAX) { return EAI_SYSTEM; }
  libc_lock(&resolver_lock);
  for(unsigned i = 0; generation == cache_generation && i < DNS_CACHE; i++) {
    if(dns_cache[i].expires > start && dns_cache[i].type == type && !strcmp(dns_cache[i].name, original)) {
      *answer = dns_cache[i].answer;
      libc_unlock(&resolver_lock);
      return 0;
    }
  }
  libc_unlock(&resolver_lock);
  uint32_t ttl = UINT32_MAX; uint64_t deadline = start + DNS_DEADLINE_MS;
  char visited[4][DNS_NAME_MAX];
  for(unsigned depth = 0; depth < 4; depth++) {
    for(unsigned i = 0; i < depth; i++) { if(!strcmp(visited[i], name)) { return EAI_FAIL; } }
    strcpy(visited[depth], name); rc = EAI_AGAIN;
    for(unsigned attempt = 0; attempt < 2; attempt++) {
      for(unsigned i = 0; i < count; i++) {
        uint64_t now = dns_now(); if(now == UINT64_MAX) { return EAI_SYSTEM; }
        if(now >= deadline) { return EAI_AGAIN; }
        uint64_t until = now + 1000; if(until > deadline) { until = deadline; }
        rc = dns_exchange(&servers[i], name, type, until, answer);
        if(!rc || rc == DNS_ALIAS) { goto answered; }
        if(rc == EAI_NONAME || rc == EAI_MEMORY || rc == EAI_SYSTEM) { return rc; }
      }
    }
    return rc;
answered:
    if(answer->ttl < ttl) { ttl = answer->ttl; }
    if(rc == DNS_ALIAS) { strcpy(name, answer->name); continue; }
    // Expiry starts before the exchange, conservatively accounting for CNAME
    // lookups and response processing. Never extend the authoritative TTL.
    uint64_t expires = start + (uint64_t)(ttl > 86400 ? 86400 : ttl) * 1000;
    if(ttl && expires > dns_now()) {
      libc_lock(&resolver_lock);
      if(generation != cache_generation) { libc_unlock(&resolver_lock); return 0; }
      unsigned slot = cache_next++ % DNS_CACHE;
      strcpy(dns_cache[slot].name, original); dns_cache[slot].type = type;
      dns_cache[slot].answer = *answer; dns_cache[slot].expires = expires;
      libc_unlock(&resolver_lock);
    }
    return 0;
  }
  return EAI_FAIL;
}
void freeaddrinfo(struct addrinfo* result) {
  while(result) { struct addrinfo* next = result->ai_next; free(result->ai_canonname); free(result); result = next; }
}
int getaddrinfo(const char* node, const char* service, const struct addrinfo* hints, struct addrinfo** result) {
  if(!result) { return EAI_FAIL; } *result = NULL;
  struct addrinfo options = hints ? *hints : (struct addrinfo){0};
  if(options.ai_flags & ~(AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST | AI_NUMERICSERV)) { return EAI_BADFLAGS; }
  if(options.ai_family != AF_UNSPEC && options.ai_family != AF_INET) { return EAI_FAMILY; }
  if(options.ai_socktype && options.ai_socktype != SOCK_STREAM && options.ai_socktype != SOCK_DGRAM) {
    return EAI_SOCKTYPE;
  }
  if(options.ai_protocol && options.ai_protocol != IPPROTO_TCP && options.ai_protocol != IPPROTO_UDP) {
    return EAI_SERVICE;
  }
  if(options.ai_protocol == IPPROTO_TCP && options.ai_socktype == SOCK_DGRAM) { return EAI_SOCKTYPE; }
  if(options.ai_protocol == IPPROTO_UDP && options.ai_socktype == SOCK_STREAM) { return EAI_SOCKTYPE; }
  unsigned port = 0;
  if(service) {
    if(!*service) { return EAI_SERVICE; }
    for(size_t i = 0; service[i]; i++) {
      if(i >= 5 || service[i] < '0' || service[i] > '9') { return EAI_SERVICE; }
      port = port * 10 + service[i] - '0'; if(port > 65535) { return EAI_SERVICE; }
    }
  }
  if(!node && !service) { return EAI_NONAME; }
  dns_answer_t answer = {0}; struct in_addr numeric;
  if(!node) { answer.address[0] = options.ai_flags & AI_PASSIVE ? 0 : 0x7f000001; answer.count = 1; }
  else if(inet_pton(AF_INET, node, &numeric) == 1) {
    answer.address[0] = ntohl(numeric.s_addr); answer.count = 1; strcpy(answer.name, node);
  } else {
    if(options.ai_flags & AI_NUMERICHOST) { return EAI_NONAME; }
    char name[DNS_NAME_MAX]; int rc = dns_normalize(node, name); if(rc) { return rc; }
    if(!strcmp(name, "localhost")) { answer.address[0] = 0x7f000001; answer.count = 1; strcpy(answer.name, name); }
    else { rc = dns_resolve(name, DNS_A, &answer); if(rc) { return rc; } }
  }
  struct addrinfo** tail = result;
  for(unsigned i = 0; i < answer.count; i++) {
    for(unsigned type = SOCK_STREAM; type <= SOCK_DGRAM; type++) {
      unsigned protocol = type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP;
      if((options.ai_socktype && (unsigned)options.ai_socktype != type) ||
         (options.ai_protocol && (unsigned)options.ai_protocol != protocol)) { continue; }
      struct address_result { struct addrinfo info; struct sockaddr_in address; };
      struct address_result* item = calloc(1, sizeof(*item));
      if(!item) { freeaddrinfo(*result); *result = NULL; return EAI_MEMORY; }
      item->address = (struct sockaddr_in){.sin_family=AF_INET,.sin_port=htons(port),
        .sin_addr={htonl(answer.address[i])}};
      item->info = (struct addrinfo){.ai_flags=options.ai_flags,.ai_family=AF_INET,.ai_socktype=type,
        .ai_protocol=protocol,.ai_addrlen=sizeof(item->address),.ai_addr=(void*)&item->address};
      *tail = &item->info; tail = &item->info.ai_next;
    }
  }
  if(node && (options.ai_flags & AI_CANONNAME)) {
    (*result)->ai_canonname = strdup(answer.name);
    if(!(*result)->ai_canonname) { freeaddrinfo(*result); *result = NULL; return EAI_MEMORY; }
  }
  return 0;
}
int getnameinfo(const struct sockaddr* address, socklen_t length, char* host, socklen_t host_length,
                char* service, socklen_t service_length, int flags) {
  if(flags & ~(NI_NUMERICHOST | NI_NUMERICSERV | NI_NOFQDN | NI_NAMEREQD | NI_DGRAM)) { return EAI_BADFLAGS; }
  if(!address || length < sizeof(struct sockaddr_in) || address->sa_family != AF_INET) { return EAI_FAMILY; }
  if((host_length && !host) || (service_length && !service)) { return EAI_FAIL; }
  if(!host_length && !service_length) { return EAI_NONAME; }
  const struct sockaddr_in* ipv4 = (const void*)address;
  char host_text[DNS_NAME_MAX] = {0}, service_text[6];
  if(host_length) {
    if(!(flags & NI_NUMERICHOST)) {
      uint32_t ip = ntohl(ipv4->sin_addr.s_addr); char query[80];
      snprintf(query, sizeof(query), "%u.%u.%u.%u.in-addr.arpa", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24);
      dns_answer_t answer; int rc = dns_resolve(query, DNS_PTR, &answer);
      if(!rc) {
        strcpy(host_text, answer.name);
        if(flags & NI_NOFQDN) { char* dot = strchr(host_text, '.'); if(dot) { *dot = 0; } }
      } else if((flags & NI_NAMEREQD) || rc == EAI_SYSTEM || rc == EAI_MEMORY) { return rc; }
    }
    if(!host_text[0] && !inet_ntop(AF_INET, &ipv4->sin_addr, host_text, sizeof(host_text))) { return EAI_SYSTEM; }
    if(strlen(host_text) >= host_length) { return EAI_OVERFLOW; }
  }
  snprintf(service_text, sizeof(service_text), "%u", ntohs(ipv4->sin_port));
  if(service_length && strlen(service_text) >= service_length) { return EAI_OVERFLOW; }
  if(host_length) { strcpy(host, host_text); } if(service_length) { strcpy(service, service_text); }
  return 0;
}
const char* gai_strerror(int error) {
  switch(error) {
    case 0: return "Success";
    case EAI_BADFLAGS: return "Unsupported resolver flags";
    case EAI_NONAME: return "Name or address not found";
    case EAI_AGAIN: return "DNS temporarily unavailable";
    case EAI_FAIL: return "Invalid DNS response or resolver failure";
    case EAI_FAMILY: return "Unsupported address family";
    case EAI_SOCKTYPE: return "Unsupported socket type";
    case EAI_SERVICE: return "Unsupported service (use a numeric port)";
    case EAI_MEMORY: return "Resolver allocation failed";
    case EAI_SYSTEM: return "Resolver system call failed (see errno)";
    case EAI_OVERFLOW: return "Resolver output buffer too small";
    default: return "Unknown resolver error";
  }
}
