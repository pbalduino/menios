#ifndef MENIOS_DNS_WIRE_H
#define MENIOS_DNS_WIRE_H
#include <stdint.h>
#include <stddef.h>
#define DNS_PACKET_MAX 4096
#define DNS_NAME_MAX 256
#define DNS_ADDRESS_MAX 8
#define DNS_A 1
#define DNS_PTR 12
#define DNS_IGNORE 1
#define DNS_TRUNCATED 2
#define DNS_ALIAS 3
typedef struct {
  uint32_t address[DNS_ADDRESS_MAX], ttl;
  unsigned count;
  char name[DNS_NAME_MAX];
} dns_answer_t;
int dns_normalize(const char* input, char output[DNS_NAME_MAX]);
int dns_query(uint8_t* packet, size_t capacity, uint16_t id, const char* name, unsigned type);
int dns_parse(const uint8_t* packet, size_t length, uint16_t id, const char* name,
              unsigned type, dns_answer_t* answer);
#endif
