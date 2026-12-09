#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <menios/net.h>

static char output[8192];
static unsigned opened, closed, started, polled, paused, resolved, freed, actions;
static unsigned expected_size, expected_destination;
static int results[4], start_error, get_error, sleep_error, open_error, dns_error;
static unsigned interrupt_poll, interrupt_pause, retry_get, retry_sleep;
static struct sigaction installed;

static int capture(const char* format, ...) {
  va_list args;
  va_start(args, format);
  size_t used = strlen(output);
  int n = vsnprintf(output + used, sizeof(output) - used, format, args);
  va_end(args);
  assert(n >= 0 && (size_t)n < sizeof(output) - used);
  return n;
}
static int fake_puts(const char* text) { return capture("%s\n", text); }
static void fake_perror(const char* text) { capture("%s: %s\n", text, strerror(errno)); }
static int fake_open(const char* path, int flags, ...) {
  assert(!strcmp(path, "/dev/netctl") && flags == O_RDWR);
  opened++;
  if(open_error) { errno = open_error; return -1; }
  return 7;
}
static int fake_close(int fd) { assert(fd == 7); closed++; return 0; }
static int fake_sigaction(int signo, const struct sigaction* action, struct sigaction* old) {
  assert(signo == SIGINT);
  if(old) { *old = installed; }
  if(action) { installed = *action; }
  actions++;
  return 0;
}
static int fake_ioctl(int fd, unsigned long op, ...) {
  assert(fd == 7);
  va_list args;
  va_start(args, op);
  net_ping_t* ping = va_arg(args, net_ping_t*);
  va_end(args);
  if(op == NET_PING_START) {
    assert(ping->destination == expected_destination);
    assert(ping->payload_size == expected_size && ping->timeout_ms == 3000);
    if(start_error) { errno = start_error; return -1; }
    started++;
    assert(started <= 4);
    return 0;
  }
  assert(op == NET_PING_GET);
  polled++;
  if(interrupt_poll == polled) { installed.sa_handler(SIGINT); errno = EINTR; return -1; }
  if(retry_get) { errno = retry_get-- == 2 ? EINTR : EAGAIN; return -1; }
  if(get_error) { errno = get_error; return -1; }
  ping->result = results[started - 1];
  ping->elapsed_us = started * 100;
  return 0;
}
static int fake_sleep(const struct timespec* request, struct timespec* remaining) {
  assert(request->tv_sec == 0 || request->tv_sec == 1);
  paused++;
  if(interrupt_pause == paused) { installed.sa_handler(SIGINT); errno = EINTR; return -1; }
  if(retry_sleep) {
    retry_sleep--;
    *remaining = (struct timespec){.tv_nsec = 1};
    errno = EINTR;
    return -1;
  }
  if(sleep_error) { errno = sleep_error; return -1; }
  return 0;
}
static int fake_resolve(const char* name, const char* service, const struct addrinfo* hints,
                        struct addrinfo** result) {
  assert(!strcmp(name, "host.test") && !service && hints->ai_family == AF_INET);
  static struct sockaddr_in address;
  static struct addrinfo info;
  resolved++;
  if(dns_error) { return EAI_NONAME; }
  address = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(expected_destination)};
  info = (struct addrinfo){.ai_addr = (struct sockaddr*)&address};
  *result = &info;
  return 0;
}
static void fake_free(struct addrinfo* result) { assert(result); freed++; }
int netctl_tcp(int argc, char** argv) { (void)argc; (void)argv; abort(); }
int netctl_udp(int argc, char** argv) { (void)argc; (void)argv; abort(); }
int netctl_network(int argc, char** argv) { (void)argc; (void)argv; abort(); }
int netctl_dhcp(int control, unsigned index, const char* action) {
  (void)control; (void)index; (void)action; abort();
}
#define main netctl_main
#define printf capture
#define puts fake_puts
#define perror fake_perror
#define open fake_open
#define close fake_close
#define ioctl fake_ioctl
#define nanosleep fake_sleep
#define getaddrinfo fake_resolve
#define freeaddrinfo fake_free
// Keep the struct tag intact while replacing the function.
#define sigaction(...) fake_sigaction(__VA_ARGS__)
#include "../app/netctl/netctl.c"
#undef main
#undef printf
#undef puts
#undef perror
#undef open
#undef close
#undef ioctl
#undef nanosleep
#undef sigaction
#undef getaddrinfo
#undef freeaddrinfo

static void reset(void) {
  output[0] = 0;
  opened = closed = started = polled = paused = resolved = freed = actions = 0;
  expected_size = 32; expected_destination = 0x7f000001;
  memset(results, 0, sizeof(results));
  start_error = get_error = sleep_error = open_error = dns_error = 0;
  interrupt_poll = interrupt_pause = retry_get = retry_sleep = 0;
  installed = (struct sigaction){.sa_handler = SIG_IGN};
}
static int run(int argc, char** argv) {
  int result = netctl_main(argc, argv);
  assert(closed == (opened && !open_error ? 1u : 0u));
  assert(installed.sa_handler == SIG_IGN);
  return result;
}
#define RUN(...) run((int)(sizeof((char*[]){__VA_ARGS__}) / sizeof(char*)), (char*[]){__VA_ARGS__})
static void contains(const char* text) { assert(strstr(output, text)); }

int main(void) {
  reset();
  assert(RUN("netctl", "ping", "127.0.0.1") == 0);
  assert(started == 1 && !paused && !resolved && actions == 2);
  contains("1 packets transmitted, 1 received, 0.0% packet loss");
  contains("time=100 us seq=1 bytes=32");
  contains("rtt min/avg/max = 100/100/100 us");

  reset(); expected_size = 1472; results[1] = -ETIMEDOUT;
  assert(RUN("netctl", "ping", "-c", "3", "127.0.0.1", "-s", "1472") == 1);
  assert(started == 3 && paused == 2);
  contains("seq=2:"); contains("3 packets transmitted, 2 received, 33.3% packet loss");
  contains("rtt min/avg/max = 100/200/300 us");

  reset(); expected_size = 0; results[0] = results[1] = -ETIMEDOUT;
  assert(RUN("netctl", "ping", "127.0.0.1", "-s", "0", "-c", "2") == 1);
  contains("2 packets transmitted, 0 received, 100.0% packet loss");
  assert(!strstr(output, "rtt min"));

  const char* bad_counts[] = {"0", "1001", "-1", "+1", "", "1x", "4294967297", "99999999999999999999"};
  for(unsigned i = 0; i < sizeof(bad_counts)/sizeof(*bad_counts); i++) {
    reset();
    assert(RUN("netctl", "ping", "127.0.0.1", "-c", (char*)bad_counts[i]) == 2);
    assert(!opened && !resolved);
  }
  reset(); assert(RUN("netctl", "ping", "127.0.0.1", "-s", "1473") == 2);
  assert(RUN("netctl", "ping", "127.0.0.1", "-s", "-1") == 2);
  assert(RUN("netctl", "ping", "127.0.0.1", "-c", "1", "-c", "2") == 2);
  assert(RUN("netctl", "ping", "127.0.0.1", "-s", "1", "-s", "2") == 2);
  assert(RUN("netctl", "ping", "-c", "1") == 2);
  assert(RUN("netctl", "ping", "127.0.0.1", "-c") == 2);
  assert(RUN("netctl", "ping", "127.0.0.1", "-x") == 2);
  assert(RUN("netctl", "ping", "127.0.0.1", "127.0.0.2") == 2);
  assert(RUN("netctl", "ping") == 2);
  assert(!opened);

  reset(); retry_get = 2; retry_sleep = 1;
  assert(RUN("netctl", "ping", "host.test") == 0);
  assert(resolved == 1 && freed == 1 && started == 1 && polled == 3 && paused == 2);
  reset(); dns_error = 1;
  assert(RUN("netctl", "ping", "host.test") == 1 && !opened && !freed);
  reset(); open_error = EIO;
  assert(RUN("netctl", "ping", "127.0.0.1") == 1 && !closed);
  reset(); start_error = EBUSY;
  assert(RUN("netctl", "ping", "127.0.0.1") == 1);
  contains("0 packets transmitted, 0 received");
  reset(); get_error = EIO;
  assert(RUN("netctl", "ping", "127.0.0.1") == 1);
  contains("1 packets transmitted, 0 received");
  reset(); retry_get = 1; sleep_error = EIO;
  assert(RUN("netctl", "ping", "127.0.0.1") == 1 && polled == 1);

  reset(); interrupt_poll = 1;
  assert(RUN("netctl", "ping", "127.0.0.1", "-c", "1000") == 130);
  assert(started == 1); contains("1 packets transmitted, 0 received");
  reset(); interrupt_pause = 1;
  assert(RUN("netctl", "ping", "127.0.0.1", "-c", "3") == 130);
  assert(started == 1); contains("1 packets transmitted, 1 received");
  reset(); sleep_error = EIO;
  assert(RUN("netctl", "ping", "127.0.0.1", "-c", "3") == 1 && started == 1);
  puts("netctl ping: arguments, payload bounds, loss/RTT, DNS, errors, retries and interruption passed");
  return 0;
}
