#include <kernel/net.h>
#include <kernel/ipv4.h>
#include <kernel/udp.h>
#include <kernel/tcp.h>
#include <kernel/file.h>
#include <kernel/thread.h>
#include <kernel/serial.h>
#include <string.h>
#include <kernel/user_buffer.h>
#include <sys/fcntl.h>
#include <errno.h>

void net_udp_selftest_poll(void);
void net_tcp_selftest_poll(void);
extern const socket_protocol_t tcp_protocol;
static kthread_t network_thread;
static char_device_t control_device;

static int control_ioctl(file_t* file, unsigned long op, void* user) {
  bool config_op = op == NET_CONFIG_SET || op == NET_CONFIG_GET;
  bool route_op = op == NET_ROUTE_SET || op == NET_ROUTE_GET || op == NET_ROUTE_DELETE || op == NET_ROUTE_LOOKUP;
  bool ping_op = op == NET_PING_START || op == NET_PING_GET;
  bool dhcp_op = op >= NET_DHCP_CLAIM && op <= NET_DHCP_DROP;
  bool policy_op = op >= NET_POLICY_CLAIM && op <= NET_POLICY_COMMIT;
  bool input_only = op == NET_CONFIG_SET || op == NET_ROUTE_SET || op == NET_ROUTE_DELETE || op == NET_PING_START;
  if(!config_op && !route_op && !ping_op && !dhcp_op && !policy_op &&
     op != NET_TCP_SNAPSHOT && op != NET_DNS_GET && op != NET_ARP_GET && op != NET_ARP_RESOLVE) { return -ENOTTY; }
  if((input_only || op == NET_ARP_RESOLVE || (dhcp_op && op != NET_DHCP_GET) ||
      (policy_op && op != NET_POLICY_GET)) &&
     !(file->mode & FILE_MODE_WRITE)) { return -EBADF; }
  union {
    net_config_t config; net_neighbor_t neighbor; net_route_t route; net_ping_t ping;
    net_dhcp_t dhcp; net_policy_request_t policy; net_dns_t dns; net_tcp_snapshot_t tcp;
  } data;
  size_t size = op == NET_TCP_SNAPSHOT ? sizeof(data.tcp) : policy_op ? sizeof(data.policy) : op == NET_DNS_GET ? sizeof(data.dns) :
                dhcp_op ? sizeof(data.dhcp) : config_op ? sizeof(data.config) : route_op ? sizeof(data.route) :
                ping_op ? sizeof(data.ping) : sizeof(data.neighbor);
  if(!user_buffer_valid(user, size, !input_only) || !user_buffer_in(&data, user, size)) {
    return -EFAULT;
  }
  int rc;
  if(op == NET_CONFIG_SET) { return net_configure(&data.config); }
  if(op == NET_CONFIG_GET) { rc = net_configuration(&data.config); }
  else if(policy_op) { rc = net_policy_control(file, op, &data.policy); }
  else if(op == NET_TCP_SNAPSHOT) { rc = net_tcp_snapshot(&data.tcp); }
  else if(op == NET_DNS_GET) { rc = net_dns_get(&data.dns); }
  else if(dhcp_op) { rc = net_dhcp_control(file, op, &data.dhcp); }
  else if(route_op) { rc = net_route_control(op, &data.route); }
  else if(ping_op) { rc = net_ping_control(file->private_data, op, &data.ping); }
  else { rc = net_neighbor(&data.neighbor, op == NET_ARP_RESOLVE); }
  if(rc == 0 && !input_only && !user_buffer_out(user, &data, size)) { return -EFAULT; }
  return rc;
}

static int control_stat(file_t* file, struct stat* st) {
  (void)file;
  memset(st, 0, sizeof(*st));
  st->st_mode = S_IFCHR | 0666;
  st->st_nlink = 1;
  st->st_rdev = control_device.dev;
  return 0;
}

static int control_close(file_t* file) {
  net_policy_close(file);
  net_dhcp_close(file);
  net_ping_close(file->private_data);
  return 0;
}

static const file_ops_t control_ops = {.ioctl = control_ioctl, .stat = control_stat, .close = control_close};

static int control_open(char_device_t* device, int flags, file_t** out) {
  (void)device;
  unsigned mode;
  switch(flags & O_ACCMODE) {
    case O_RDONLY: mode = FILE_MODE_READ; break;
    case O_WRONLY: mode = FILE_MODE_WRITE; break;
    case O_RDWR: mode = FILE_MODE_READ | FILE_MODE_WRITE; break;
    default: return -EINVAL;
  }
  void* ping = net_ping_open();
  if(!ping) { return -ENFILE; }
  *out = file_create(&control_ops, ping, mode);
  if(!*out) { net_ping_close(ping); }
  return *out ? 0 : -ENOMEM;
}

static int network_worker(void* argument) {
  (void)argument;
  for(;;) {
    net_dhcp_poll();
    net_stack_poll();
    net_tcp_poll();
    net_tcp_selftest_poll();
    net_udp_selftest_poll();
    socket_wait_poll();
    ksleep(5);
  }
  return 0;
}

void net_stack_start(void) {
  net_ipv4_initialize();
  net_udp_initialize();
  net_tcp_initialize();
  socket_protocol_register(&tcp_protocol);
  socket_protocol_register(&udp_protocol);
  if(kthread_create(&network_thread, "network", network_worker, NULL)) {
    serial_printf("net: protocol worker unavailable\n");
    return;
  }
  control_device = (char_device_t){.name = "netctl", .minor_count = 1,
    .access_mode = FILE_MODE_READ | FILE_MODE_WRITE, .open = control_open};
  if(char_device_register(&control_device)) {
    serial_printf("net: configuration device unavailable\n");
  }
}
