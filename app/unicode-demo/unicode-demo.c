#include <menios/unicode.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int show(const char *text) {
  char normalized[1024];
  if(unicode_normalize_nfc(text, normalized, sizeof(normalized)) == (size_t)-1) {
    fputs("unicode-demo: invalid UTF-8 or text too long\n", stderr);
    return 1;
  }
  puts(normalized);
  for(const char *s = normalized; *s;) {
    uint32_t cp;
    size_t n;
    if(utf8_decode(s, &cp, &n)) return 1;
    printf("U+%04X  %u bytes  %d cells\n", (unsigned)cp, (unsigned)n, unicode_width(cp));
    s += n;
  }
  return 0;
}

static int benchmark(void) {
  struct timespec start, stop;
  if(clock_gettime(CLOCK_MONOTONIC, &start)) return 1;
  for(unsigned i = 0; i < 1000; ++i) {
    int order;
    if(unicode_compare("Straße-é", "STRASSE-e\xcc\x81", true, &order) || order) return 1;
  }
  if(clock_gettime(CLOCK_MONOTONIC, &stop)) return 1;
  long long ns = (long long)(stop.tv_sec - start.tv_sec) * 1000000000LL +
                 stop.tv_nsec - start.tv_nsec;
  printf("1000 canonical caseless comparisons in %lld microseconds\n", ns / 1000);
  return 0;
}

int main(int argc, char **argv) {
  if(argc == 2 && !strcmp(argv[1], "--bench")) return benchmark();
  if(argc == 1) return show("ação Ελληνικά Ж 猫 🍌");
  for(int i = 1; i < argc; ++i) if(show(argv[i])) return 1;
  return 0;
}
