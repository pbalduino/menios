#ifndef MENIOS_INCLUDE_KERNEL_NET_H
#define MENIOS_INCLUDE_KERNEL_NET_H

#include <kernel/netdev.h>
#include <menios/net.h>

#define NET_ETH_IPV4 0x0800
#define NET_ETH_ARP 0x0806
#define NET_MTU 1500

// Protocol state is serialized by this lock. Order: stack -> netdev; never reverse.
uint64_t net_lock(void);
void net_unlock(uint64_t flags);
uint16_t net_read16(const uint8_t* data);
uint32_t net_read32(const uint8_t* data);
void net_write16(uint8_t* data, uint16_t value);
void net_write32(uint8_t* data, uint32_t value);
bool net_ipv4_unicast(uint32_t address);
bool net_mask_valid(uint32_t mask);
bool net_on_link(const net_config_t* config, uint32_t address);
int net_configure(const net_config_t* config);
int net_configure_locked(const net_config_t* config);
bool net_dhcp_owned_locked(unsigned interface);
int net_dhcp_control(void* owner, unsigned long operation, net_dhcp_t* lease);
void net_dhcp_close(void* owner);
void net_dhcp_poll(void);
int net_policy_control(void*, unsigned long, net_policy_request_t*);
void net_policy_close(void*);
int net_dns_get(net_dns_t*);
int net_configuration(net_config_t* config);
int net_neighbor(net_neighbor_t* neighbor, bool resolve);
void net_stack_poll(void);
void net_stack_start(void);
void net_bootstrap_enable(void);

// The following operations require net_lock; callbacks cannot sleep or reenter public APIs.
const net_config_t* net_config_locked(unsigned index);
int net_arp_resolve_locked(unsigned index, uint32_t address, uint8_t mac[6]);
int net_ethernet_send_locked(unsigned index, const uint8_t mac[6], uint16_t type,
                             const void* payload, size_t length);
typedef void (*net_ipv4_input_fn)(unsigned index, const uint8_t* packet, size_t length, bool link_broadcast);
typedef void (*net_config_changed_fn)(unsigned index);
void net_protocol_attach(net_ipv4_input_fn input, net_config_changed_fn changed);
void net_protocol_timer(void (*tick)(void));

#endif
