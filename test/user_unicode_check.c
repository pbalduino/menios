#include <errno.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <menios/unicode.h>
#include <unistd.h>
#include <wchar.h>

#define CHECK(expr) do { if(!(expr)) { printf("unicode failure at %d: %s\n", __LINE__, #expr); return 1; } } while(0)

static int codec(void) {
  char bytes[5];
  uint32_t decoded;
  size_t used;
  // Round-trip every Unicode scalar and check that the encoder writes exactly its width.
  for(uint32_t cp = 0; cp <= 0x10ffff; ++cp) {
    memset(bytes, 0x55, sizeof(bytes));
    size_t n = utf8_encode(cp, bytes);
    if(cp >= 0xd800 && cp <= 0xdfff) { CHECK(n == 0 && bytes[0] == 0x55); continue; }
    size_t expected = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    CHECK(n == expected && bytes[n] == 0x55);
    CHECK(!utf8_decode_n(bytes, n, &decoded, &used) && decoded == cp && used == n);
    CHECK(utf8_decode_n(bytes, n-1, &decoded, &used) == -2 && used == 0);
  }
  CHECK(!utf8_encode(0x110000, bytes));
  const char* bad[] = {"\x80", "\xbf", "\xc0\x80", "\xc1\xbf", "\xe0\x9f\xbf",
                       "\xed\xa0\x80", "\xf0\x8f\xbf\xbf", "\xf4\x90\x80\x80",
                       "\xf5", "\xff", "\xe2\x82", "\xe2\x41", "\xf0\x90\x80"};
  for(size_t i=0; i<sizeof(bad)/sizeof(*bad); ++i) {
    CHECK(!utf8_validate(bad[i], strlen(bad[i])));
    CHECK(utf8_strlen(bad[i]) == (size_t)-1 && utf8_decode(bad[i], &decoded, &used) == -1);
  }
  CHECK(utf8_validate("a\0é€🍌", 11) && !utf8_validate("a\0\xff", 3));
  CHECK(utf8_strlen("aé€🍌") == 4 && utf8_strlen("") == 0);
  CHECK(!utf8_decode("🍌", &decoded, &used) && decoded == 0x1f34c && used == 4);
  return 0;
}

static void* decode_in_thread(void* unused) {
  (void)unused;
  wchar_t wc;
  return mbrtowc(&wc, "€", 3, NULL) == 3 && wc == L'€' ? NULL : (void*)1;
}

static int conversions(void) {
  mbstate_t state = {0};
  wchar_t wc = 99, output[8];
  char bytes[16];
  for(size_t split=1; split<4; ++split) {
    CHECK(mbrtowc(&wc, "🍌", split, &state) == (size_t)-2 && !mbsinit(&state));
    CHECK(mbrtowc(&wc, "🍌"+split, 4-split, &state) == 4-split && wc == 0x1f34c && mbsinit(&state));
  }
  CHECK(mbrtowc(&wc, "", 0, &state) == (size_t)-2);
  CHECK(mbrtowc(&wc, "", 1, &state) == 0 && !wc);
  CHECK(mbrlen("\xe0", 1, NULL) == (size_t)-2);
  CHECK(mbrlen("\x80", 1, NULL) == (size_t)-1 && errno == EILSEQ);
  CHECK(mbrtowc(NULL, "\xc3", 1, NULL) == (size_t)-2);
  pthread_t thread;
  void* result;
  CHECK(!pthread_create(&thread, NULL, decode_in_thread, NULL));
  CHECK(!pthread_join(thread, &result) && !result);
  CHECK(mbrtowc(&wc, "\xa9", 1, NULL) == 1 && wc == L'é');
  CHECK(wcrtomb(bytes, -1, &state) == (size_t)-1 && errno == EILSEQ);
  CHECK(wctomb(bytes, L'€') == 3 && !memcmp(bytes, "€", 3));
  CHECK(mblen("é", 2) == 2 && mbtowc(&wc, "é", 2) == 2 && wc == L'é');
  CHECK(btowc('A') == L'A' && btowc(0x80) == WEOF && wctob(L'é') == EOF);
  CHECK(mbstowcs(NULL, "é€🍌", 0) == 3 && wcstombs(NULL, L"é€🍌", 0) == 9);
  const char* s = "é🍌";
  CHECK(mbsrtowcs(output, &s, 1, &state) == 1 && output[0] == L'é' && !strcmp(s,"🍌"));
  CHECK(mbsrtowcs(output, &s, 8, &state) == 1 && !s && !wcscmp(output,L"🍌"));
  const wchar_t* w = L"é🍌";
  memset(bytes, '?', sizeof(bytes));
  CHECK(wcsrtombs(bytes, &w, 4, &state) == 2 && *w == L'🍌' && bytes[2] == '?');
  CHECK(wcsrtombs(bytes, &w, sizeof(bytes), &state) == 4 && !w && !strcmp(bytes,"🍌"));
  CHECK(wcslen(wcscat(wcscpy(output,L"é"),L"🍌")) == 2 && wcschr(output,L'🍌') == output+1);
  return 0;
}

static int streams(void) {
  wchar_t buf[64], wc;
  int n = 0, consumed = 0;
  double d = 0;
  CHECK(swprintf(buf, 64, L"%ls/%s %04d %.1f%n", L"ação", "🍌", 7, 2.5, &consumed) == 15);
  CHECK(!wcscmp(buf,L"ação/🍌 0007 2.5") && consumed == 15);
  CHECK(swprintf(buf, 2, L"€🍌") < 0);
  CHECK(swscanf(L"€ 🍌 17 2.5", L"%lc %ls %d %lf%n", &wc, buf, &n, &d, &consumed) == 4);
  CHECK(wc == L'€' && !wcscmp(buf,L"🍌") && n == 17 && d == 2.5 && consumed == 10);

  char narrow[32];
  CHECK(snprintf(narrow, sizeof(narrow), "%5.3ls/%lc", L"é€", (wint_t)L'🍌') == 10);
  CHECK(!strcmp(narrow, "   é/🍌"));
  CHECK(sscanf("🍌 é€", "%lc %2ls", &wc, buf) == 2 && wc == L'🍌' && !wcscmp(buf,L"é€"));

  const char* path = "/tmp/unicode-check";
  FILE* f = fopen(path,"w+");
  CHECK(f && !fwide(f,0));
  CHECK(fwprintf(f,L"%ls %d🍌\n",L"é",17) == 6 && fwide(f,0) > 0);
  CHECK(fputc('x',f) == EOF);
  rewind(f);
  CHECK(fwscanf(f,L"%ls %d",buf,&n) == 2 && !wcscmp(buf,L"é") && n == 17);
  CHECK(fgetwc(f) == L'🍌' && ungetwc(L'🍌',f) == L'🍌');
  CHECK(fgetws(buf,64,f) == buf && !wcscmp(buf,L"🍌\n"));
  CHECK(fgetwc(f) == WEOF && feof(f));
  CHECK(freopen(path,"r",f) && !fwide(f,0));
  char raw[32];
  size_t len = strlen("é 17🍌\n");
  CHECK(fread(raw,1,sizeof(raw),f) == len && !memcmp(raw,"é 17🍌\n",len));
  CHECK(fwide(f,1) < 0 && fgetwc(f) == WEOF);
  CHECK(freopen(path,"w",f) && fwrite("\xe2\x82",1,2,f) == 2);
  CHECK(freopen(path,"r",f) && fgetwc(f) == WEOF && ferror(f) && errno == EILSEQ);
  CHECK(!fclose(f) && !unlink(path));
  return 0;
}

static int international_text(void) {
  char text[64];
  int order;
  CHECK(unicode_normalize_nfc("ac\xcc\xa7" "a\xcc\x83o", text, sizeof(text)) == 6);
  CHECK(!strcmp(text, "ação"));
  CHECK(!unicode_compare("Straße", "STRASSE", true, &order) && !order);
  const char *path = "/home/.unicode-check-ação-🍌";
  FILE *f = fopen(path, "w");
  CHECK(f && fputs("Ελληνικά", f) >= 0 && !fclose(f));
  f = fopen(path, "r");
  CHECK(f && fgets(text, sizeof(text), f) && !strcmp(text, "Ελληνικά"));
  CHECK(!fclose(f));
  DIR *dir = opendir("/home");
  CHECK(dir);
  bool found = false;
  struct dirent *entry;
  while((entry = readdir(dir))) {
    if(!strcmp(entry->d_name, path + 6)) found = true;
  }
  CHECK(!closedir(dir) && found);
  /* ext2 preserves the exact spelling of the directory entry. */
  CHECK(!fopen("/home/.unicode-check-ac\xcc\xa7" "a\xcc\x83o-🍌", "r"));
  CHECK(!unlink(path));
  return 0;
}

int main(int argc, char** argv) {
  if(argc == 2 && !strcmp(argv[1], "--stdio")) {
    wchar_t word[16];
    int number;
    if(wscanf(L"%15ls %d", word, &number) != 2) { return 1; }
    return wprintf(L"WIDE_STDIO %ls %d 🍌\n", word, number) < 0;
  }
  if(codec() || conversions() || streams() || international_text()) { return 1; }
  puts("UNICODE_OK");
  return 0;
}
