#include <kernel/net.h>
#include <kernel/kernel.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <string.h>

#define SECOND 1000000000ull
#define ARP_LIFETIME (60 * SECOND)
#define ARP_RETRIES 3

typedef struct {
  uint32_t address;
  uint8_t mac[6];
  unsigned state, attempts;
  uint64_t deadline;
} arp_entry_t;

static spinlock_t stack_lock;
static bool bootstrap_enabled;
static net_config_t configs[NETDEV_MAX_DEVICES];
static arp_entry_t neighbors[NETDEV_MAX_DEVICES][NET_ARP_ENTRIES];
static net_ipv4_input_fn ipv4_input;
static net_config_changed_fn config_changed;
static void (*protocol_tick)(void);
static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};

uint64_t net_lock(void) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&stack_lock);
  return flags;
}

void net_unlock(uint64_t flags) {
  spinlock_unlock(&stack_lock);
  interrupts_restore(flags);
}

uint16_t net_read16(const uint8_t* p) { return ((uint16_t)p[0] << 8) | p[1]; }
uint32_t net_read32(const uint8_t* p) { return ((uint32_t)net_read16(p) << 16) | net_read16(p + 2); }
void net_write16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
void net_write32(uint8_t* p, uint32_t v) { net_write16(p, v >> 16); net_write16(p + 2, v); }

bool net_ipv4_unicast(uint32_t address) {
  return (address >> 24) != 0 && (address >> 24) != 127 && (address >> 24) < 224;
}

bool net_mask_valid(uint32_t mask) {
  uint32_t inverse = ~mask;
  return mask != 0 && (inverse & (inverse + 1)) == 0;
}

bool net_on_link(const net_config_t* config, uint32_t address) {
  if(!config || !config->address || !net_ipv4_unicast(address) ||
     (address & config->netmask) != (config->address & config->netmask)) {
    return false;
  }
  uint32_t host = address & ~config->netmask;
  return config->netmask >= 0xfffffffeu || (host != 0 && host != ~config->netmask);
}

const net_config_t* net_config_locked(unsigned index) {
  return index < netdev_count() ? &configs[index] : NULL;
}

int net_configure_locked(const net_config_t* config) {
  if(!config || config->reserved) { return -EINVAL; }
  if(config->interface >= netdev_count()) { return -ENODEV; }
  if(config->address ? (!net_mask_valid(config->netmask) || !net_on_link(config, config->address))
                     : config->netmask != 0) {
    return -EINVAL;
  }
  unsigned index = config->interface;
  configs[index] = *config;
  memset(neighbors[index], 0, sizeof(neighbors[index]));
  netdev_t* dev = netdev_get(index);
  uint64_t dev_flags = netdev_lock(dev);
  dev->protocol_enabled = bootstrap_enabled || config->address != 0;
  dev->protocol_head = dev->protocol_count = 0;
  netdev_unlock(dev, dev_flags);
  if(config_changed) { config_changed(index); }
  return 0;
}

int net_configure(const net_config_t* config) {
  if(!config) { return -EINVAL; }
  uint64_t flags = net_lock();
  int rc = net_dhcp_owned_locked(config->interface) ? -EBUSY : net_configure_locked(config);
  net_unlock(flags);
  return rc;
}

void net_bootstrap_enable(void) {
  uint64_t flags = net_lock();
  bootstrap_enabled = true;
  for(unsigned i = 0; i < netdev_count(); i++) {
    netdev_t* dev = netdev_get(i);
    uint64_t df = netdev_lock(dev);
    dev->protocol_enabled = true;
    netdev_unlock(dev, df);
  }
  net_unlock(flags);
}

int net_configuration(net_config_t* config) {
  if(!config || config->interface >= netdev_count()) { return -ENODEV; }
  uint64_t flags = net_lock();
  unsigned index = config->interface;
  *config = configs[index];
  config->interface = index;
  net_unlock(flags);
  return 0;
}

void net_protocol_attach(net_ipv4_input_fn input, net_config_changed_fn changed) {
  uint64_t flags = net_lock();
  ipv4_input = input;
  config_changed = changed;
  net_unlock(flags);
}

void net_protocol_timer(void (*tick)(void)) {
  uint64_t flags = net_lock();
  protocol_tick = tick;
  net_unlock(flags);
}

int net_ethernet_send_locked(unsigned index, const uint8_t mac[6], uint16_t type,
                             const void* payload, size_t length) {
  netdev_t* dev = netdev_get(index);
  if(!dev) { return -ENODEV; }
  if(length > NET_MTU) { return -EMSGSIZE; }
  if(!mac || (!payload && length)) { return -EINVAL; }
  uint8_t frame[NETDEV_FRAME_MAX];
  memcpy(frame, mac, 6);
  uint64_t flags = netdev_lock(dev);
  memcpy(frame + 6, dev->mac, 6);
  netdev_unlock(dev, flags);
  net_write16(frame + 12, type);
  memcpy(frame + 14, payload, length);
  return netdev_transmit(dev, frame, length + 14);
}

static int arp_send(unsigned index, uint16_t op, uint32_t target, const uint8_t* mac) {
  uint8_t p[28] = {0};
  net_write16(p, 1);
  net_write16(p + 2, NET_ETH_IPV4);
  p[4] = 6;
  p[5] = 4;
  net_write16(p + 6, op);
  netdev_t* dev = netdev_get(index);
  uint64_t flags = netdev_lock(dev);
  memcpy(p + 8, dev->mac, 6);
  netdev_unlock(dev, flags);
  net_write32(p + 14, configs[index].address);
  if(op == 2) { memcpy(p + 18, mac, 6); }
  net_write32(p + 24, target);
  return net_ethernet_send_locked(index, mac, NET_ETH_ARP, p, sizeof(p));
}

static void arp_tick(unsigned index, arp_entry_t* entry, uint64_t now) {
  if(entry->state == NET_NEIGHBOR_EMPTY || now < entry->deadline) { return; }
  if(entry->state != NET_NEIGHBOR_PENDING) {
    memset(entry, 0, sizeof(*entry));
    return;
  }
  if(entry->attempts == ARP_RETRIES) {
    entry->state = NET_NEIGHBOR_FAILED;
    entry->deadline = now + 5 * SECOND;
    return;
  }
  // Even driver pressure is bounded; callers retry after the failure cooldown.
  (void)arp_send(index, 1, entry->address, broadcast);
  entry->attempts++;
  entry->deadline = now + SECOND;
}

static arp_entry_t* arp_find(unsigned index, uint32_t address, bool allocate) {
  arp_entry_t* free_entry = NULL;
  uint64_t now = ns_from_boot();
  for(unsigned i = 0; i < NET_ARP_ENTRIES; i++) {
    arp_entry_t* entry = &neighbors[index][i];
    arp_tick(index, entry, now);
    if(entry->state && entry->address == address) { return entry; }
    if(!entry->state && !free_entry) { free_entry = entry; }
  }
  return allocate ? free_entry : NULL;
}

int net_arp_resolve_locked(unsigned index, uint32_t address, uint8_t mac[6]) {
  const net_config_t* config = net_config_locked(index);
  if(!config) { return -ENODEV; }
  if(!config->address) { return -EADDRNOTAVAIL; }
  if(!net_on_link(config, address) || address == config->address) { return -EINVAL; }
  netdev_t* dev = netdev_get(index);
  uint64_t flags = netdev_lock(dev);
  bool up = dev->running && dev->link_up;
  netdev_unlock(dev, flags);
  if(!up) { return -ENETDOWN; }
  arp_entry_t* entry = arp_find(index, address, true);
  if(!entry) { return -ENOBUFS; }
  if(!entry->state) {
    *entry = (arp_entry_t){.address = address, .state = NET_NEIGHBOR_PENDING};
    arp_tick(index, entry, ns_from_boot());
  }
  if(entry->state == NET_NEIGHBOR_REACHABLE) {
    memcpy(mac, entry->mac, 6);
    return 0;
  }
  return entry->state == NET_NEIGHBOR_FAILED ? -EHOSTUNREACH : -EAGAIN;
}

int net_neighbor(net_neighbor_t* neighbor, bool resolve) {
  if(!neighbor || neighbor->interface >= netdev_count()) { return -ENODEV; }
  if(!resolve && neighbor->index >= NET_ARP_ENTRIES) { return -EINVAL; }
  uint64_t flags = net_lock();
  int rc = 0;
  if(resolve) {
    rc = net_arp_resolve_locked(neighbor->interface, neighbor->address, neighbor->mac);
  } else {
    arp_entry_t* entry = &neighbors[neighbor->interface][neighbor->index];
    uint64_t now = ns_from_boot();
    arp_tick(neighbor->interface, entry, now);
    neighbor->address = entry->address;
    neighbor->state = entry->state;
    memcpy(neighbor->mac, entry->mac, 6);
    neighbor->remaining_ms = entry->deadline > now ? (entry->deadline - now) / 1000000 : 0;
  }
  memset(neighbor->reserved, 0, sizeof(neighbor->reserved));
  net_unlock(flags);
  return rc;
}

static void arp_input(unsigned index, const uint8_t* frame, size_t length) {
  if(length < 42) { return; }
  const uint8_t* p = frame + 14;
  uint16_t op = net_read16(p + 6);
  uint32_t source = net_read32(p + 14), target = net_read32(p + 24);
  if(net_read16(p) != 1 || net_read16(p + 2) != NET_ETH_IPV4 || p[4] != 6 || p[5] != 4 ||
     (op != 1 && op != 2) || !netdev_valid_mac(p + 8) || memcmp(frame + 6, p + 8, 6) ||
     target != configs[index].address || source == target ||
     (source != 0 && !net_on_link(&configs[index], source))) {
    return;
  }
  if(op == 2) {
    netdev_t* dev = netdev_get(index);
    uint64_t flags = netdev_lock(dev);
    bool ours = memcmp(p + 18, dev->mac, 6) == 0;
    netdev_unlock(dev, flags);
    if(!ours || source == 0 || !arp_find(index, source, false)) { return; }
  }
  if(source) {
    arp_entry_t* entry = arp_find(index, source, op == 1);
    if(entry) {
      *entry = (arp_entry_t){.address = source, .state = NET_NEIGHBOR_REACHABLE,
                             .deadline = ns_from_boot() + ARP_LIFETIME};
      memcpy(entry->mac, p + 8, 6);
    }
  }
  if(op == 1) { (void)arp_send(index, 2, source, p + 8); }
}

void net_stack_poll(void) {
  // Bounded work per interface; IRQ handlers only enqueue/copy frames.
  for(unsigned index = 0; index < netdev_count(); index++) {
    for(unsigned count = 0; count < NETDEV_RX_QUEUE_SIZE; count++) {
      uint8_t frame[NETDEV_FRAME_MAX];
      size_t length;
      uint64_t flags = net_lock();
      int rc = netdev_protocol_receive(netdev_get(index), frame, &length);
      if(rc == 0 && (configs[index].address || bootstrap_enabled) && length >= 14) {
        netdev_t* dev = netdev_get(index);
        uint64_t df = netdev_lock(dev);
        bool ours = !memcmp(frame, dev->mac, 6) || !memcmp(frame, broadcast, 6);
        netdev_unlock(dev, df);
        if(ours && netdev_valid_mac(frame + 6)) {
          uint16_t type = net_read16(frame + 12);
          if(type == NET_ETH_ARP && configs[index].address) { arp_input(index, frame, length); }
          else if(type == NET_ETH_IPV4 && ipv4_input) {
            ipv4_input(index, frame + 14, length - 14, !memcmp(frame, broadcast, 6));
          }
        }
      }
      net_unlock(flags);
      if(rc != 0) { break; }
    }
    uint64_t flags = net_lock();
    for(unsigned i = 0; i < NET_ARP_ENTRIES; i++) {
      arp_tick(index, &neighbors[index][i], ns_from_boot());
    }
    net_unlock(flags);
  }
  uint64_t flags = net_lock();
  if(protocol_tick) { protocol_tick(); }
  net_unlock(flags);
}
