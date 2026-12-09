#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define UDP_ECHO_MAX 1472u
#define UDP_ECHO_COUNT_MAX 1000u

static volatile int udp_stop;

static void udp_interrupt(int signo) { udp_stop = signo; }

static int udp_number(const char* text, unsigned maximum, unsigned* value) {
  unsigned result = 0;
  if(!*text) { return -1; }
  for(; *text; text++) {
    if(*text < '0' || *text > '9') { return -1; }
    unsigned digit = (unsigned)(*text - '0');
    if(result > (maximum - digit) / 10) { return -1; }
    result = result * 10 + digit;
  }
  if(!result || result > maximum) { return -1; }
  *value = result;
  return 0;
}

static int udp_timeout(int fd, int option, long milliseconds) {
  struct timeval timeout = {.tv_sec = milliseconds / 1000, .tv_usec = (milliseconds % 1000) * 1000};
  return setsockopt(fd, SOL_SOCKET, option, &timeout, sizeof(timeout));
}

static int udp_client(int fd, const struct sockaddr_in* peer, const char* host,
                      const unsigned char* payload, size_t size) {
  if(udp_timeout(fd, SO_RCVTIMEO, 3000) || connect(fd, (const void*)peer, sizeof(*peer))) {
    perror("udp client"); return 1;
  }
  ssize_t sent;
  do { sent = send(fd, payload, size, 0); } while(sent < 0 && errno == EINTR && !udp_stop);
  if(udp_stop) { return 128 + udp_stop; }
  if(sent < 0) { perror("udp send"); return 1; }
  if((size_t)sent != size) { puts("udp: incomplete datagram send"); return 1; }

  unsigned char buffer[UDP_ECHO_MAX];
  struct iovec vector = {.iov_base = buffer, .iov_len = sizeof(buffer)};
  struct msghdr message = {.msg_iov = &vector, .msg_iovlen = 1};
  ssize_t received;
  do { received = recvmsg(fd, &message, 0); } while(received < 0 && errno == EINTR && !udp_stop);
  if(udp_stop) { return 128 + udp_stop; }
  if(received < 0) {
    if(errno == EAGAIN || errno == EWOULDBLOCK) { puts("udp: reply timed out after 3000 ms"); }
    else { perror("udp receive"); }
    return 1;
  }
  if((message.msg_flags & MSG_TRUNC) || (size_t)received != size || memcmp(buffer, payload, size)) {
    puts("udp: reply does not match the sent datagram"); return 1;
  }
  printf("udp reply from %s:%u: %u bytes verified\n", host, (unsigned)ntohs(peer->sin_port), (unsigned)size);
  if(size && fwrite(buffer, 1, size, stdout) != size) { return 1; }
  if(size) { puts(""); }
  return fflush(stdout) == EOF ? 1 : 0;
}

static int udp_server(int fd, const struct sockaddr_in* local, const char* address, unsigned count) {
  // A short receive timeout also handles a signal arriving just before recvmsg.
  if(udp_timeout(fd, SO_RCVTIMEO, 250) || bind(fd, (const void*)local, sizeof(*local))) {
    perror("udp server"); return 1;
  }
  printf("udp echo server: %s:%u ready\n", address, (unsigned)ntohs(local->sin_port));
  if(fflush(stdout) == EOF) { return 1; }
  unsigned echoed = 0;
  int status = 0;
  while(!udp_stop && (!count || echoed < count)) {
    unsigned char buffer[UDP_ECHO_MAX];
    struct sockaddr_in peer = {0};
    struct iovec vector = {.iov_base = buffer, .iov_len = sizeof(buffer)};
    struct msghdr message = {.msg_name = &peer, .msg_namelen = sizeof(peer),
                            .msg_iov = &vector, .msg_iovlen = 1};
    ssize_t received = recvmsg(fd, &message, 0);
    if(udp_stop) { break; }
    if(received < 0) {
      if(errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) { continue; }
      perror("udp receive"); status = 1; break;
    }
    // Never echo a truncated datagram or send to an incomplete source address.
    if((message.msg_flags & MSG_TRUNC) || (size_t)received > sizeof(buffer) ||
       message.msg_namelen < sizeof(peer) || peer.sin_family != AF_INET || !peer.sin_port) {
      fputs("udp: discarded invalid or oversized datagram\n", stderr);
      continue;
    }
    ssize_t sent;
    do { sent = sendto(fd, buffer, (size_t)received, 0, (const void*)&peer, sizeof(peer)); }
    while(sent < 0 && errno == EINTR && !udp_stop);
    if(udp_stop) { break; }
    if(sent < 0) { perror("udp send"); status = 1; break; }
    if(sent != received) { fputs("udp: incomplete datagram send\n", stderr); status = 1; break; }
    echoed++;
  }
  printf("udp echo server: %u datagrams echoed\n", echoed);
  if(fflush(stdout) == EOF) { status = 1; }
  return udp_stop ? 128 + udp_stop : status;
}

int netctl_udp(int argc, char** argv) {
  bool server = argc > 2 && !strcmp(argv[2], "server");
  bool client = argc > 2 && !strcmp(argv[2], "client");
  unsigned port, count = 0;
  if((!server && !client) || argc < 5 || (server && argc > 6) ||
     udp_number(argv[4], 65535, &port) ||
     (server && argc == 6 && udp_number(argv[5], UDP_ECHO_COUNT_MAX, &count))) {
    goto usage;
  }
  unsigned char payload[UDP_ECHO_MAX];
  size_t size = 0;
  if(client) {
    for(int i = 5; i < argc; i++) {
      size_t length = strlen(argv[i]);
      if((i > 5 && size == sizeof(payload)) || length > sizeof(payload) - size - (i > 5)) {
        fputs("udp: message exceeds 1472 bytes\n", stderr); return 2;
      }
      if(i > 5) { payload[size++] = ' '; }
      memcpy(payload + size, argv[i], length);
      size += length;
    }
  }
  struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
  if(inet_pton(AF_INET, argv[3], &address.sin_addr) != 1) {
    if(server) { goto usage; }
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *result;
    int error = getaddrinfo(argv[3], NULL, &hints, &result);
    if(error) { fprintf(stderr, "udp: %s\n", gai_strerror(error)); return 1; }
    address.sin_addr = ((struct sockaddr_in*)result->ai_addr)->sin_addr;
    freeaddrinfo(result);
  }

  struct sigaction action = {.sa_handler = udp_interrupt}, old_int, old_term;
  sigemptyset(&action.sa_mask);
  udp_stop = 0;
  if(sigaction(SIGINT, &action, &old_int)) { perror("udp signal"); return 1; }
  if(sigaction(SIGTERM, &action, &old_term)) {
    perror("udp signal"); sigaction(SIGINT, &old_int, NULL); return 1;
  }
  int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  int status = 1;
  if(fd < 0) { perror("udp socket"); }
  else {
    if(udp_timeout(fd, SO_SNDTIMEO, 3000)) { perror("udp timeout"); }
    else if(udp_stop) { status = 128 + udp_stop; }
    else if(server) { status = udp_server(fd, &address, argv[3], count); }
    else { status = udp_client(fd, &address, argv[3], payload, size); }
    close(fd);
  }
  // Restore both handlers even if one restoration fails.
  if(sigaction(SIGINT, &old_int, NULL)) { perror("udp signal"); status = 1; }
  if(sigaction(SIGTERM, &old_term, NULL)) { perror("udp signal"); status = 1; }
  return status;

usage:
  fputs("usage: netctl udp client HOST PORT [MESSAGE ...] | udp server ADDRESS PORT [COUNT]\n"
        "       port 1..65535, count 1..1000 (default: until interrupted), message up to 1472 bytes\n", stderr);
  return 2;
}
