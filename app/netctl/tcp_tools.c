#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <menios/net.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define TCP_TOOL_BUFFER 4096u
#define TCP_TOOL_TIMEOUT 5000
static volatile int tcp_stop;
static void tcp_interrupt(int signo) { tcp_stop = signo; }

static int tcp_number(const char* text, unsigned maximum, unsigned* value) {
  unsigned n = 0;
  if(!*text) { return -1; }
  for(; *text; text++) {
    if(*text < '0' || *text > '9') { return -1; }
    unsigned digit = (unsigned)(*text-'0');
    if(n > (maximum-digit)/10) { return -1; }
    n = n*10+digit;
  }
  if(!n || n > maximum) { return -1; }
  *value = n; return 0;
}
static int tcp_timeout(int fd, int option, long ms) {
  struct timeval timeout = {.tv_sec=ms/1000,.tv_usec=(ms%1000)*1000};
  return setsockopt(fd, SOL_SOCKET, option, &timeout, sizeof(timeout));
}
static bool tcp_again(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static int tcp_milliseconds(uint64_t* result) {
  struct timespec now;
  if(clock_gettime(CLOCK_MONOTONIC, &now)) { return -1; }
  *result = (uint64_t)now.tv_sec*1000 + now.tv_nsec/1000000;
  return 0;
}

// Pump both directions with fixed buffers; sending the entire input first can
// deadlock against an echo peer once both TCP receive windows fill.
static int tcp_transfer(int fd, const unsigned char* payload, size_t size, bool verify) {
  unsigned char input[TCP_TOOL_BUFFER], output[TCP_TOOL_BUFFER];
  size_t in_size=0, in_offset=0, out_size=0, out_offset=0, supplied=0, verified=0;
  bool input_eof=false, peer_eof=false, write_closed=false;
  int old_flags[2] = {-1, -1}, status=1;
  uint64_t last;
  if(!verify) {
    for(int i = 0; i < 2; i++) {
      struct stat st;
      if(fstat(i, &st)) { goto error; }
      if(S_ISREG(st.st_mode)) { continue; }
      if(!S_ISFIFO(st.st_mode)) { errno=EINVAL; goto error; }
      old_flags[i] = fcntl(i, F_GETFL);
      if(old_flags[i] < 0 || fcntl(i, F_SETFL, old_flags[i] | O_NONBLOCK)) { goto error; }
    }
  }
  if(fcntl(fd, F_SETFL, O_NONBLOCK) || tcp_milliseconds(&last)) { goto error; }
  while(!tcp_stop) {
    bool progress=false;
    if(!in_size && !input_eof) {
      ssize_t n;
      if(verify) {
        size_t part = size-supplied;
        if(part > sizeof(input)) { part = sizeof(input); }
        memcpy(input, payload+supplied, part); supplied += part; n = (ssize_t)part;
      } else { n = read(STDIN_FILENO, input, sizeof(input)); }
      if(n > 0) { in_size=(size_t)n; in_offset=0; progress=true; }
      else if(n == 0) { input_eof=true; progress=true; }
      else if(!tcp_again()) { goto error; }
    }
    if(in_size) {
      ssize_t n = send(fd, input+in_offset, in_size, MSG_NOSIGNAL);
      if(n > 0) { in_offset += n; in_size -= n; progress=true; }
      else if(n == 0) { errno=EPIPE; goto error; }
      else if(!tcp_again()) { goto error; }
    }
    if(input_eof && !in_size && !write_closed) {
      if(shutdown(fd, SHUT_WR) == 0) { write_closed=true; progress=true; }
      else if(!tcp_again() && errno != ENOBUFS) { goto error; }
    }
    if(!out_size && !peer_eof) {
      ssize_t n = recv(fd, output, sizeof(output), 0);
      if(n > 0) {
        progress=true;
        if(verify) {
          if((size_t)n > size-verified || memcmp(output, payload+verified, (size_t)n)) {
            fputs("tcp: reply does not match the sent bytes\n", stderr); goto done;
          }
          verified += n;
        } else { out_size=(size_t)n; out_offset=0; }
      } else if(n == 0) { peer_eof=true; progress=true; }
      else if(!tcp_again()) { goto error; }
    }
    if(out_size) {
      ssize_t n = write(STDOUT_FILENO, output+out_offset, out_size);
      if(n > 0) { out_offset += n; out_size -= n; progress=true; }
      else if(n == 0) { errno=EIO; goto error; }
      else if(!tcp_again()) { goto error; }
    }
    if(input_eof && write_closed && peer_eof && !out_size) {
      if(verify && verified != size) {
        fputs("tcp: reply ended before all bytes were echoed\n", stderr); goto done;
      }
      status=0; break;
    }
    uint64_t now;
    if(tcp_milliseconds(&now)) { goto error; }
    if(progress) { last=now; }
    else {
      if(now-last >= TCP_TOOL_TIMEOUT) { errno=ETIMEDOUT; goto error; }
      if(nanosleep(&(struct timespec){.tv_nsec=5000000}, NULL) && errno != EINTR) { goto error; }
    }
  }
  goto done;
error:
  if(!tcp_stop) { perror("tcp transfer"); }
done:
  if(tcp_stop) { status=128+tcp_stop; }
  // stdin/stdout may share open file descriptions with the shell. Restore flags.
  for(int i = 1; i >= 0; i--) {
    if(old_flags[i] >= 0 && fcntl(i, F_SETFL, old_flags[i])) { perror("tcp flags"); status=1; }
  }
  return status;
}

static int tcp_echo_session(int fd) {
  unsigned char data[TCP_TOOL_BUFFER];
  if(tcp_timeout(fd, SO_RCVTIMEO, TCP_TOOL_TIMEOUT) || tcp_timeout(fd, SO_SNDTIMEO, TCP_TOOL_TIMEOUT)) { return 1; }
  while(!tcp_stop) {
    ssize_t n = recv(fd, data, sizeof(data), 0);
    if(n == 0) { return shutdown(fd, SHUT_WR) ? 1 : 0; }
    if(n < 0) { if(errno == EINTR) { continue; } return 1; }
    size_t offset=0;
    while(offset < (size_t)n && !tcp_stop) {
      ssize_t sent = send(fd, data+offset, (size_t)n-offset, MSG_NOSIGNAL);
      if(sent > 0) { offset += sent; }
      else if(sent < 0 && errno == EINTR) { continue; }
      else { if(sent == 0) { errno=EPIPE; } return 1; }
    }
  }
  return 128+tcp_stop;
}
static int tcp_server(int fd, const struct sockaddr_in* local, const char* name, unsigned count) {
  if(bind(fd, (const void*)local, sizeof(*local)) || listen(fd, 8) || tcp_timeout(fd, SO_RCVTIMEO, 250)) {
    perror("tcp server"); return 1;
  }
  printf("tcp echo server: %s:%u ready\n", name, (unsigned)ntohs(local->sin_port));
  if(fflush(stdout) == EOF) { return 1; }
  unsigned accepted=0, failed=0;
  while(!tcp_stop && (!count || accepted < count)) {
    int peer = accept(fd, NULL, NULL);
    if(peer < 0) {
      if(tcp_again() || errno == ECONNABORTED) { continue; }
      perror("tcp accept"); return 1;
    }
    accepted++;
    int rc = tcp_echo_session(peer);
    if(rc && !tcp_stop) { perror("tcp echo"); failed++; }
    close(peer);
  }
  printf("tcp echo server: %u connections handled, %u failed\n", accepted, failed);
  if(fflush(stdout) == EOF) { return 1; }
  return tcp_stop ? 128+tcp_stop : failed ? 1 : 0;
}

static void tcp_print_address(uint32_t address, unsigned port) {
  printf("%u.%u.%u.%u:%u", address>>24, (address>>16)&255, (address>>8)&255, address&255, port);
}
static int tcp_show(void) {
  static const char* states[] = {"CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED",
    "FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT", "BOUND"};
  net_tcp_snapshot_t snapshot = {.version=NET_TCP_SNAPSHOT_VERSION};
  int fd = open("/dev/netctl", O_RDONLY);
  if(fd < 0) { perror("tcp show"); return 1; }
  int rc = ioctl(fd, NET_TCP_SNAPSHOT, &snapshot);
  if(rc) { perror("tcp show"); close(fd); return 1; }
  close(fd);
  if(snapshot.version != NET_TCP_SNAPSHOT_VERSION || snapshot.count > NET_TCP_ROWS) {
    fputs("tcp: invalid snapshot\n", stderr); return 1;
  }
  puts("STATE LOCAL PEER RECV-Q SEND-Q PENDING");
  for(unsigned i = 0; i < snapshot.count; i++) {
    const net_tcp_row_t* row = &snapshot.rows[i];
    printf("%s ", row->state < sizeof(states)/sizeof(*states) ? states[row->state] : "UNKNOWN");
    tcp_print_address(row->local_address, row->local_port); putchar(' ');
    tcp_print_address(row->peer_address, row->peer_port);
    printf(" %u %u %u\n", row->receive_bytes, row->send_bytes, row->pending);
  }
  return fflush(stdout) == EOF ? 1 : 0;
}

int netctl_tcp(int argc, char** argv) {
  if(argc == 3 && !strcmp(argv[2], "show")) { return tcp_show(); }
  bool server=argc>2 && !strcmp(argv[2], "server"), client=argc>2 && !strcmp(argv[2], "client");
  bool relay=argc>2 && !strcmp(argv[2], "connect");
  unsigned port, count=0;
  if(argc < 5 || (!server && !client && !relay) || (relay && argc != 5) ||
     (server && argc > 6) || !argv[3][0] || tcp_number(argv[4], 65535, &port) ||
     (server && argc == 6 && tcp_number(argv[5], 1000, &count))) { goto usage; }
  if(relay) {
    struct stat st;
    if(fstat(STDIN_FILENO, &st)) { perror("tcp input"); return 1; }
    if(!S_ISREG(st.st_mode) && !S_ISFIFO(st.st_mode)) {
      fputs("tcp connect: redirect input from a regular file or pipe\n", stderr); return 2;
    }
  }
  unsigned char payload[TCP_TOOL_BUFFER]; size_t size=0;
  if(client) {
    for(int i = 5; i < argc; i++) {
      size_t length = strlen(argv[i]);
      if((i > 5 && size == sizeof(payload)) || length > sizeof(payload)-size-(i>5)) {
        fputs("tcp: echo message exceeds 4096 bytes\n", stderr); return 2;
      }
      if(i > 5) { payload[size++]=' '; }
      memcpy(payload+size, argv[i], length); size += length;
    }
  }
  struct sockaddr_in address = {.sin_family=AF_INET,.sin_port=htons((uint16_t)port)};
  if(inet_pton(AF_INET, argv[3], &address.sin_addr) != 1) {
    if(server) { goto usage; }
    struct addrinfo hints = {.ai_family=AF_INET,.ai_socktype=SOCK_STREAM}, *result;
    int rc = getaddrinfo(argv[3], NULL, &hints, &result);
    if(rc) { fprintf(stderr, "tcp: %s\n", gai_strerror(rc)); return 1; }
    address.sin_addr = ((struct sockaddr_in*)result->ai_addr)->sin_addr; freeaddrinfo(result);
  }
  int signals[] = {SIGINT, SIGTERM, SIGPIPE}; struct sigaction old[3]; unsigned installed=0;
  tcp_stop=0; int status=1, fd=-1;
  for(; installed < 3; installed++) {
    struct sigaction action = {.sa_handler=signals[installed] == SIGPIPE ? SIG_IGN : tcp_interrupt};
    sigemptyset(&action.sa_mask);
    if(sigaction(signals[installed], &action, &old[installed])) { perror("tcp signal"); goto done; }
  }
  fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if(fd < 0) { perror("tcp socket"); goto done; }
  if(tcp_stop) { status=128+tcp_stop; goto done; }
  if(server) { status=tcp_server(fd, &address, argv[3], count); }
  else {
    if(tcp_timeout(fd, SO_SNDTIMEO, TCP_TOOL_TIMEOUT) || connect(fd, (const void*)&address, sizeof(address))) {
      if(!tcp_stop) { perror("tcp connect"); } status=tcp_stop ? 128+tcp_stop : 1;
    } else {
      status=tcp_transfer(fd, payload, size, client);
      if(!status && client) {
        printf("tcp reply from %s:%u: %u bytes verified\n", argv[3], port, (unsigned)size);
        if(size && fwrite(payload, 1, size, stdout) != size) { status=1; }
        if(size) { puts(""); }
        if(fflush(stdout) == EOF) { status=1; }
      }
    }
  }
done:
  if(fd >= 0) { close(fd); }
  while(installed) {
    installed--;
    if(sigaction(signals[installed], &old[installed], NULL)) { perror("tcp signal"); status=1; }
  }
  return status;
usage:
  fputs("usage: netctl tcp client HOST PORT [MESSAGE ...] | tcp server ADDRESS PORT [COUNT]\n"
        "       netctl tcp connect HOST PORT < INPUT > OUTPUT | tcp show\n"
        "       port 1..65535, count 1..1000 (default: until interrupted), echo message up to 4096 bytes\n", stderr);
  return 2;
}
