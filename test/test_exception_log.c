#define MENIOS_KERNEL 1
#include <unity.h>
#include <string.h>
#include "../src/kernel/arch/x86_64/idt.c"

static char serial_output[4096];
static char screen_output[4096];
static size_t screen_len;
static unsigned serial_calls;

int serial_puts(const char* text) {
  serial_calls++;
  strcat(serial_output, text);
  return (int)strlen(text);
}

int fb_putchar(int ch) {
  screen_output[screen_len++] = (char)ch;
  screen_output[screen_len] = 0;
  return ch;
}

int vsnprintk(char* buffer, size_t size, const char* fmt, va_list args) {
  return vsnprintf(buffer, size, fmt, args);
}

void setUp(void) {
  serial_output[0] = screen_output[0] = 0;
  screen_len = serial_calls = 0;
}
void tearDown(void) {}

static void test_exception_reaches_each_sink_once_without_process_stdout(void) {
  exception_log("fault %u at %s\n", 14u, "address");
  TEST_ASSERT_EQUAL_STRING("fault 14 at address\n", serial_output);
  TEST_ASSERT_EQUAL_STRING(serial_output, screen_output);
  TEST_ASSERT_EQUAL_UINT(1, serial_calls);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_exception_reaches_each_sink_once_without_process_stdout);
  return UNITY_END();
}
