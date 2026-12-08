#include "dns_wire.h"
#include <netdb.h>
#include <string.h>
#include <stdbool.h>
static uint16_t dns_read16(const uint8_t* p) { return ((uint16_t)p[0] << 8) | p[1]; }
static uint32_t dns_read32(const uint8_t* p) { return ((uint32_t)dns_read16(p) << 16) | dns_read16(p + 2); }
static void dns_write16(uint8_t* p, unsigned value) { p[0] = value >> 8; p[1] = value; }
static char dns_lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c; }
static bool dns_character(unsigned c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}
int dns_normalize(const char* input, char output[DNS_NAME_MAX]) {
  if(!input) { return EAI_NONAME; }
  size_t length = strnlen(input, DNS_NAME_MAX), label = 0;
  if(length && input[length - 1] == '.') { length--; }
  if(!length || length > 253) { return EAI_NONAME; }
  for(size_t i = 0; i < length; i++) {
    unsigned c = (unsigned char)input[i];
    if(c == '.') { if(!label) { return EAI_NONAME; } label = 0; }
    else if(!dns_character(c) || ++label > 63) { return EAI_NONAME; }
    output[i] = dns_lower(c);
  }
  if(!label) { return EAI_NONAME; }
  output[length] = 0; return 0;
}
int dns_query(uint8_t* packet, size_t capacity, uint16_t id, const char* name, unsigned type) {
  char normalized[DNS_NAME_MAX];
  int rc = dns_normalize(name, normalized); if(rc) { return rc; }
  size_t length = strlen(normalized);
  if(capacity < length + 18 || (type != DNS_A && type != DNS_PTR)) { return EAI_FAIL; }
  memset(packet, 0, 12); dns_write16(packet, id); packet[2] = 1; packet[5] = 1;
  size_t offset = 12, start = 0;
  for(size_t i = 0; i <= length; i++) {
    if(!normalized[i] || normalized[i] == '.') {
      packet[offset++] = i - start; memcpy(packet + offset, normalized + start, i - start);
      offset += i - start; start = i + 1;
    }
  }
  packet[offset++] = 0; dns_write16(packet + offset, type); dns_write16(packet + offset + 2, 1);
  return offset + 4;
}
// Every pointer must refer to prior wire data. The additional step bound catches
// label/pointer cycles and pathological chains without recursion or allocation.
static int dns_name(const uint8_t* packet, size_t length, size_t* offset, char out[DNS_NAME_MAX]) {
  size_t position = *offset, written = 0; bool jumped = false;
  for(unsigned steps = 0; steps < 128; steps++) {
    if(position >= length) { return EAI_FAIL; }
    unsigned count = packet[position++];
    if(!count) {
      if(!jumped) { *offset = position; }
      out[written] = 0; return 0;
    }
    if((count & 0xc0) == 0xc0) {
      if(position >= length) { return EAI_FAIL; }
      unsigned target = ((count & 63) << 8) | packet[position++];
      if(target < 12 || target >= position - 2) { return EAI_FAIL; }
      if(!jumped) { *offset = position; jumped = true; }
      position = target; continue;
    }
    if(count > 63 || count > length - position || written + count + (written != 0) > 253) { return EAI_FAIL; }
    if(written) { out[written++] = '.'; }
    for(unsigned i = 0; i < count; i++) {
      unsigned c = packet[position++]; if(!dns_character(c)) { return EAI_FAIL; }
      out[written++] = dns_lower(c);
    }
  }
  return EAI_FAIL;
}
int dns_parse(const uint8_t* packet, size_t length, uint16_t id, const char* name,
              unsigned type, dns_answer_t* answer) {
  if(length < 12 || length > DNS_PACKET_MAX) { return EAI_FAIL; }
  if(dns_read16(packet) != id) { return DNS_IGNORE; }
  unsigned flags = dns_read16(packet + 2);
  if(!(flags & 0x8000) || (flags & 0x7840) || dns_read16(packet + 4) != 1) { return EAI_FAIL; }
  size_t offset = 12; char decoded[DNS_NAME_MAX];
  if(dns_name(packet, length, &offset, decoded) || offset + 4 > length) { return EAI_FAIL; }
  if(strcmp(decoded, name) || dns_read16(packet + offset) != type || dns_read16(packet + offset + 2) != 1) {
    return DNS_IGNORE;
  }
  offset += 4;
  if(flags & 0x0200) { return DNS_TRUNCATED; }
  unsigned rcode = flags & 15;
  if(rcode) { return rcode == 3 ? EAI_NONAME : rcode == 2 ? EAI_AGAIN : EAI_FAIL; }
  unsigned answers = dns_read16(packet + 6), total = answers + dns_read16(packet + 8) + dns_read16(packet + 10);
  if(total > 64) { return EAI_FAIL; }
  struct record { uint16_t owner, data, end, type, klass; uint32_t ttl; } records[64];
  for(unsigned i = 0; i < total; i++) {
    records[i].owner = offset;
    if(dns_name(packet, length, &offset, decoded) || offset + 10 > length) { return EAI_FAIL; }
    records[i].type = dns_read16(packet + offset); records[i].klass = dns_read16(packet + offset + 2);
    records[i].ttl = dns_read32(packet + offset + 4);
    unsigned size = dns_read16(packet + offset + 8); offset += 10;
    if(size > length - offset) { return EAI_FAIL; }
    records[i].data = offset; offset += size; records[i].end = offset;
  }
  if(offset != length) { return EAI_FAIL; }
  memset(answer, 0, sizeof(*answer)); strcpy(answer->name, name); answer->ttl = UINT32_MAX;
  for(unsigned depth = 0; depth < 8; depth++) {
    bool alias = false; char target[DNS_NAME_MAX] = {0};
    for(unsigned i = 0; i < answers; i++) {
      struct record* rr = &records[i]; size_t owner = rr->owner;
      if(dns_name(packet, length, &owner, decoded)) { return EAI_FAIL; }
      if(rr->klass != 1 || strcmp(decoded, answer->name)) { continue; }
      size_t data = rr->data;
      if(rr->type == 5 || (rr->type == DNS_PTR && type == DNS_PTR)) {
        if(dns_name(packet, length, &data, decoded) || data != rr->end || !decoded[0]) { return EAI_FAIL; }
        if(rr->ttl < answer->ttl) { answer->ttl = rr->ttl; }
        if(rr->type == DNS_PTR) { strcpy(answer->name, decoded); answer->count = 1; return 0; }
        if(alias && strcmp(target, decoded)) { return EAI_FAIL; }
        strcpy(target, decoded); alias = true;
      } else if(rr->type == DNS_A && type == DNS_A) {
        if(rr->end - data != 4) { return EAI_FAIL; }
        uint32_t address = dns_read32(packet + data); bool duplicate = false;
        for(unsigned j = 0; j < answer->count; j++) { if(answer->address[j] == address) { duplicate = true; } }
        if(!duplicate && answer->count < DNS_ADDRESS_MAX) { answer->address[answer->count++] = address; }
        if(rr->ttl < answer->ttl) { answer->ttl = rr->ttl; }
      }
    }
    if(answer->count) { return alias ? EAI_FAIL : 0; }
    if(!alias) { return depth ? DNS_ALIAS : EAI_NONAME; }
    if(!strcmp(answer->name, target)) { return EAI_FAIL; }
    strcpy(answer->name, target);
  }
  return EAI_FAIL;
}
