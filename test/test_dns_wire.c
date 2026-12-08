#include <unity.h>
#include "../src/libc/dns_wire.c"
static uint8_t packet[4096];
static size_t length;
void setUp(void) { memset(packet, 0, sizeof(packet)); length = 0; }
void tearDown(void) {}
static void response(const char* name, unsigned type, unsigned answers) {
  length = dns_query(packet, sizeof(packet), 123, name, type);
  packet[2] = 0x81; packet[3] = 0x80; dns_write16(packet + 6, answers);
}
static size_t record(unsigned type, unsigned ttl, const void* data, unsigned size) {
  packet[length++] = 0xc0; packet[length++] = 0x0c;
  dns_write16(packet + length, type); dns_write16(packet + length + 2, 1);
  packet[length + 4] = ttl >> 24; packet[length + 5] = ttl >> 16;
  packet[length + 6] = ttl >> 8; packet[length + 7] = ttl;
  dns_write16(packet + length + 8, size); length += 10;
  size_t start = length; memcpy(packet + length, data, size); length += size; return start;
}
static void test_dns_queries_and_numeric_bounds(void) {
  char name[256];
  TEST_ASSERT_EQUAL_INT(0, dns_normalize("Example.COM.", name)); TEST_ASSERT_EQUAL_STRING("example.com", name);
  TEST_ASSERT_TRUE(dns_query(packet, sizeof(packet), 123, name, DNS_A) > 0);
  TEST_ASSERT_EQUAL_INT(EAI_NONAME, dns_normalize("a..b", name));
  char large[256]; memset(large, 'a', 255); large[255] = 0;
  TEST_ASSERT_EQUAL_INT(EAI_NONAME, dns_normalize(large, name));
  large[64] = 0; TEST_ASSERT_EQUAL_INT(EAI_NONAME, dns_normalize(large, name));
  large[63] = 0; TEST_ASSERT_EQUAL_INT(0, dns_normalize(large, name));
  TEST_ASSERT_EQUAL_INT(EAI_FAIL, dns_query(packet, 12, 123, "test", DNS_A));
}
static void test_dns_answers_ttl_and_compression(void) {
  response("example.test", DNS_A, 3);
  uint8_t ip[4] = {192, 0, 2, 1}; record(DNS_A, 60, ip, 4); ip[3] = 2;
  record(DNS_A, 20, ip, 4); record(DNS_A, 30, ip, 4);
  dns_answer_t answer;
  TEST_ASSERT_EQUAL_INT(0, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  TEST_ASSERT_EQUAL_UINT(2, answer.count); TEST_ASSERT_EQUAL_UINT(20, answer.ttl);
  TEST_ASSERT_EQUAL_HEX32(0xc0000202, answer.address[1]);
  TEST_ASSERT_EQUAL_INT(DNS_IGNORE, dns_parse(packet, length, 321, "example.test", DNS_A, &answer));
  TEST_ASSERT_EQUAL_INT(DNS_IGNORE, dns_parse(packet, length, 123, "other.test", DNS_A, &answer));
}
static void test_dns_cname_and_ptr(void) {
  response("example.test", DNS_A, 2);
  uint8_t target[] = {5,'a','l','i','a','s',0xc0,20}; // suffix 'test' in the question
  size_t cname = record(5, 10, target, sizeof(target));
  uint8_t ip[] = {192,0,2,5}; size_t owner = length;
  record(DNS_A, 30, ip, 4); packet[owner] = 0xc0 | (cname >> 8); packet[owner+1] = cname;
  dns_answer_t answer;
  TEST_ASSERT_EQUAL_INT(0, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  TEST_ASSERT_EQUAL_STRING("alias.test", answer.name); TEST_ASSERT_EQUAL_UINT(10, answer.ttl);
  response("1.2.0.192.in-addr.arpa", DNS_PTR, 1);
  uint8_t name[] = {4,'h','o','s','t',4,'t','e','s','t',0}; record(DNS_PTR, 5, name, sizeof(name));
  TEST_ASSERT_EQUAL_INT(0, dns_parse(packet, length, 123, "1.2.0.192.in-addr.arpa", DNS_PTR, &answer));
  TEST_ASSERT_EQUAL_STRING("host.test", answer.name);
}
static void test_dns_malformed_loops_truncation_and_negative(void) {
  dns_answer_t answer;
  response("example.test", DNS_A, 1); uint8_t ip[] = {192,0,2,1}; size_t start = length;
  record(DNS_A, 1, ip, 4);
  TEST_ASSERT_EQUAL_INT(EAI_FAIL, dns_parse(packet, length-1, 123, "example.test", DNS_A, &answer));
  packet[start+1] = start; // owner points to itself
  TEST_ASSERT_EQUAL_INT(EAI_FAIL, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  response("example.test", DNS_A, 1);
  uint8_t cyclic[] = {1,'a',0xc0,0}; size_t data = record(5, 1, cyclic, sizeof(cyclic));
  packet[data+3] = data; // backward pointer plus forward labels forms a cycle
  TEST_ASSERT_EQUAL_INT(EAI_FAIL, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  response("example.test", DNS_A, 1); packet[2] |= 2;
  TEST_ASSERT_EQUAL_INT(DNS_TRUNCATED, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  response("example.test", DNS_A, 0); packet[3] |= 3;
  TEST_ASSERT_EQUAL_INT(EAI_NONAME, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  packet[3] = 0x82;
  TEST_ASSERT_EQUAL_INT(EAI_AGAIN, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
  response("example.test", DNS_A, 0);
  TEST_ASSERT_EQUAL_INT(EAI_NONAME, dns_parse(packet, length, 123, "example.test", DNS_A, &answer));
}
static void test_dns_bounded_mutations(void) {
  uint32_t random = 42; dns_answer_t answer;
  for(unsigned i = 0; i < 3000; i++) {
    response("example.test", DNS_A, 1); uint8_t ip[] = {192,0,2,1}; record(DNS_A, 1, ip, 4);
    random = random * 1664525 + 1013904223;
    packet[random % length] ^= random >> 24;
    (void)dns_parse(packet, random & 1 ? length : random % length, 123, "example.test", DNS_A, &answer);
  }
}
int main(void) {
  UNITY_BEGIN(); RUN_TEST(test_dns_queries_and_numeric_bounds); RUN_TEST(test_dns_answers_ttl_and_compression);
  RUN_TEST(test_dns_cname_and_ptr); RUN_TEST(test_dns_malformed_loops_truncation_and_negative);
  RUN_TEST(test_dns_bounded_mutations); return UNITY_END();
}
