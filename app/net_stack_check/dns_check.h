#include <netdb.h>
#include <menios/resolver.h>
static int dns_check_address(const char* name, uint32_t expected) {
  struct addrinfo hints = {.ai_family=AF_INET,.ai_socktype=SOCK_STREAM,.ai_flags=AI_CANONNAME}, *result = NULL;
  int rc = getaddrinfo(name, "80", &hints, &result);
  if(rc) { printf("DNS %s: %s (%d) errno=%d\n", name, gai_strerror(rc), rc, errno); return 1; }
  bool valid = result && !result->ai_next && result->ai_addrlen == sizeof(struct sockaddr_in) &&
    ((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr == htonl(expected) &&
    ((struct sockaddr_in*)result->ai_addr)->sin_port == htons(80);
  freeaddrinfo(result); return !valid;
}
static int dns_native(void) {
  int fd = open("/dev/netctl", O_RDWR); CHECK(fd >= 0, "DNS policy control");
  net_policy_request_t policy = {0}; CHECK(!network_ready(fd, &policy), "DNS policy ready");
  net_dns_t dns = {0};
  CHECK(!ioctl(fd, NET_DNS_GET, &dns) && dns.count == 1 && dns.addresses[0] == 0x0a000202, "DNS effective settings");
  CHECK(!dns_check_address("normal.test", 0xc000022a), "DNS A");
  CHECK(!dns_check_address("Normal.TEST.", 0xc000022a), "DNS cache");
  delay(1100); CHECK(!dns_check_address("normal.test", 0xc000022a), "DNS TTL expiry");
  CHECK(!dns_check_address("alias.test", 0xc000022a), "DNS CNAME");
  CHECK(!dns_check_address("tcp.test", 0xc000022a), "DNS TCP fallback");
  CHECK(!dns_check_address("source.test", 0xc000022a), "DNS source/transaction validation");
  CHECK(!dns_check_address("retry.test", 0xc000022a), "DNS retry");
  struct addrinfo hints = {.ai_family=AF_INET,.ai_socktype=SOCK_STREAM}, *result = NULL;
  CHECK(getaddrinfo("missing.test", NULL, &hints, &result) == EAI_NONAME && !result, "DNS NXDOMAIN");
  CHECK(getaddrinfo("timeout.test", NULL, &hints, &result) == EAI_AGAIN && !result, "DNS timeout");
  CHECK(getaddrinfo("bad.test", NULL, &hints, &result) == EAI_FAIL && !result, "DNS malformed compression");
  struct sockaddr_in address = udp_address(0xc000022a, 53); char name[256], service[6];
  CHECK(!getnameinfo((void*)&address, sizeof(address), name, sizeof(name), service, sizeof(service), NI_NAMEREQD) &&
        !strcmp(name, "host.test") && !strcmp(service, "53"), "DNS PTR");
  CHECK(!dns_check_address("config.test", 0xc000022a), "DNS configuration cache baseline");
  CHECK(!network_write("/etc/network.conf", "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\n"
        "netmask=255.255.255.0\ndns=10.0.2.99\n"), "DNS write persistent override");
  CHECK(!network_command(fd, "reload", NULL, 0), "DNS reload");
  CHECK(!dns_check_address("config.test", 0xc000022b), "DNS cache invalidation after reload");
  address = udp_address(0x0a000202, 53);
  CHECK(!menios_resolver_configure(&address, 1) && !dns_check_address("config.test", 0xc000022a), "DNS manual override");
  CHECK(!menios_resolver_configure(NULL, 0) && !dns_check_address("config.test", 0xc000022b), "DNS restore policy");
  CHECK(!network_write("/etc/network.conf", "version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\n"
        "netmask=255.255.255.0\ngateway=10.0.2.2\nmetric=0\n[eth1]\nmethod=static\naddress=10.0.3.15\n"
        "netmask=255.255.255.0\ngateway=10.0.3.2\nmetric=100\ndns=192.0.2.53\n"), "DNS second NIC policy");
  CHECK(!network_command(fd, "reload", NULL, 0), "DNS second NIC reload");
  CHECK(!dns_check_address("config.test", 0xc000022b), "DNS UDP second NIC route");
  CHECK(!dns_check_address("tcp.test", 0xc000022b), "DNS TCP second NIC source route");
  CHECK(!network_write("/etc/network.conf", "version=1\n[eth0]\nmethod=disabled\n[eth1]\nmethod=disabled\n"),
        "DNS disable policy");
  CHECK(!network_command(fd, "reload", NULL, 0), "DNS disable reload");
  CHECK(getaddrinfo("config.test", NULL, &hints, &result) == EAI_AGAIN && !result, "DNS lease/settings loss");
  CHECK(!dns_check_address("192.0.2.42", 0xc000022a), "DNS numeric without network");
  close(fd); puts("STACK PASS: DNS resolver"); return 0;
}
