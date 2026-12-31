#include "unity.h"
#include "../src/kernel/framebuffer/framebuffer.c"
#include <kernel/drivers/input/keytext.h>

enum {
  surface_width = 2 * FB_MARGIN_X + 8 * 8 * MENIOS_CONSOLE_FONT_SCALE,
  surface_height = 2 * FB_MARGIN_Y + 3 * 16 * MENIOS_CONSOLE_FONT_SCALE
};
static uint32_t pixels[surface_width * surface_height];
static struct limine_framebuffer surface = {.address = pixels, .pitch = 4 * surface_width};
void setUp(void) {
  framebuffer = &surface;
  active = framebuffer_console_enabled = true;
  visible_cols = 8;
  visible_rows = 3;
  char_line_width = 8 * MENIOS_CONSOLE_FONT_SCALE;
  char_line_height = 16 * MENIOS_CONSOLE_FONT_SCALE;
  total_rows = 3;
  just_wrapped = false;
  cursor_col = cursor_row = viewport_row = pending_len = 0;
  ansi_state = ANSI_STATE_NORMAL;
  ansi_style_reset(&default_style);
  current_style = default_style;
  memset(row_versions, 0xff, sizeof(row_versions));
  ensure_row(0, &current_style);
}
void tearDown(void) {}

static void output(const char *s) {
  while(*s) fb_putchar(*s++);
}

static void render_and_edit(void) {
  fb_putchar(0xc3);
  TEST_ASSERT_EQUAL_UINT(0, cursor_col);
  fb_putchar(0xa9);
  TEST_ASSERT_EQUAL_UINT(0xe9, cell_at(0, 0)->ch);
  const uint8_t *glyph = font_glyph(0xe9, FONT_NORMAL);
  uint32_t fg, bg;
  ansi_style_effective_colors(&default_style, &fg, &bg);
  for(unsigned y = 0; y < char_line_height; y++) {
    for(unsigned x = 0; x < char_line_width; x++)
      TEST_ASSERT_EQUAL_UINT((glyph[y / MENIOS_CONSOLE_FONT_SCALE] & (128 >> (x / MENIOS_CONSOLE_FONT_SCALE))) ? fg : bg,
                             pixels[(y + FB_MARGIN_Y) * surface_width + FB_MARGIN_X + x]);
  }
  output("猫");
  TEST_ASSERT_EQUAL_UINT(3, cursor_col);
  fb_putchar('\b');
  TEST_ASSERT_EQUAL_UINT(1, cursor_col);
  TEST_ASSERT_EQUAL_UINT(' ', cell_at(0, 2)->ch);
  output("e\xcc\x81");
  TEST_ASSERT_EQUAL_UINT(0xe9, cell_at(0, 1)->ch);
  output("\xe2\x82\x1b[1mΩ");
  TEST_ASSERT_EQUAL_UINT(0xfffd, cell_at(0, 2)->ch);
  TEST_ASSERT_EQUAL_UINT(0x3a9, cell_at(0, 3)->ch);
  TEST_ASSERT_TRUE(cell_at(0, 3)->style.attrs & ANSI_ATTR_BOLD);
  output("abc猫");
  TEST_ASSERT_EQUAL_UINT(1, cursor_row);
  TEST_ASSERT_EQUAL_UINT(2, cursor_col);
  output("\x1b[1DX");
  TEST_ASSERT_EQUAL_UINT(' ', cell_at(1, 0)->ch);
  TEST_ASSERT_EQUAL_UINT('X', cell_at(1, 1)->ch);
  output("\r1234567e\xcc\x81");
  TEST_ASSERT_EQUAL_UINT(0xe9, cell_at(1, 7)->ch);
  fb_putchar('\b');
  TEST_ASSERT_EQUAL_UINT(1, cursor_row);
  TEST_ASSERT_EQUAL_UINT(7, cursor_col);
  TEST_ASSERT_EQUAL_PTR(font_glyph(0xfffd, FONT_BOLD), font_glyph(0x10ffff, FONT_BOLD));
  TEST_ASSERT_NOT_EQUAL(0, memcmp(font_glyph('E',FONT_NORMAL), font_glyph('E',FONT_BOLD),16));
}

static void keyboard(void) {
  keytext_t s = {0};
  char b[8] = {0};
  TEST_ASSERT_EQUAL_UINT(1, keytext_event(&s,0,false,true,false,false,'\'',b));
  keytext_event(&s,0x3c,false,true,true,true,0,b);
  const char accents[] = "'~\"`^";
  const char bases[] = "enuai";
  const char *expected[] = {"é","ñ","ü","à","î"};
  for(unsigned i=0; i<5; i++) {
    TEST_ASSERT_EQUAL_UINT(0,keytext_event(&s,0,false,true,false,false,accents[i],b));
    TEST_ASSERT_EQUAL_UINT(2,keytext_event(&s,0,false,true,false,false,bases[i],b));
    TEST_ASSERT_EQUAL_MEMORY(expected[i],b,2);
  }
  keytext_event(&s,0x5d,true,true,false,false,0,b);
  keytext_event(&s,0,false,true,false,false,'a',b);
  TEST_ASSERT_EQUAL_UINT(2,keytext_event(&s,0,false,true,false,false,'e',b));
  TEST_ASSERT_EQUAL_MEMORY("æ",b,2);
  keytext_event(&s,0,false,true,false,false,'~',b);
  TEST_ASSERT_EQUAL_UINT(2,keytext_event(&s,0,false,true,false,false,'q',b));
  TEST_ASSERT_EQUAL_MEMORY("~q",b,2);
  keytext_event(&s,0,false,true,false,false,'~',b);
  TEST_ASSERT_EQUAL_UINT(1,keytext_event(&s,0,false,true,false,false,' ',b));
  TEST_ASSERT_EQUAL_UINT('~',b[0]);
  keytext_event(&s,0,false,true,false,false,'~',b);
  TEST_ASSERT_EQUAL_UINT(1,keytext_event(&s,0,false,true,true,false,3,b));
  keytext_event(&s,0x3b,false,true,true,true,0,b);
  TEST_ASSERT_FALSE(s.international);
  const uint8_t keys[] = {0x4f,0x50,0x48,0x4c,0x52,0x50}; /* decimal 128502 */
  for(unsigned i=0;i<sizeof(keys);i++) keytext_event(&s,keys[i],false,true,false,true,0,b);
  TEST_ASSERT_EQUAL_UINT(4,keytext_event(&s,0x38,false,false,false,true,0,b));
  uint32_t cp;
  size_t used;
  TEST_ASSERT_EQUAL_INT(0,utf8_decode_n(b,4,&cp,&used));
  TEST_ASSERT_EQUAL_UINT(128502,cp);
}

static void bounded_codec(void) {
  const char mixed[] = "Aé€🍌";
  TEST_ASSERT_EQUAL_UINT(4, utf8_strlen(mixed));
  TEST_ASSERT_TRUE(utf8_validate(mixed, sizeof(mixed)-1));
  TEST_ASSERT_FALSE(utf8_validate(mixed, sizeof(mixed)-2));
  TEST_ASSERT_EQUAL_UINT((size_t)-1, utf8_strlen("\xed\xa0\x80"));
  TEST_ASSERT_TRUE(utf8_validate("a\0é",4));
  TEST_ASSERT_FALSE(utf8_validate("a\0\xff",3));
  for (uint32_t cp=0; cp<=0x10ffff; ++cp) {
    char bytes[5] = {0,0,0,0,85};
    size_t n=utf8_encode(cp, bytes), used;
    uint32_t decoded;
    if (cp>=0xd800 && cp<=0xdfff) { TEST_ASSERT_EQUAL_UINT(0,n); continue; }
    TEST_ASSERT_EQUAL_UINT(85, bytes[4]);
    TEST_ASSERT_EQUAL_INT(0,utf8_decode_n(bytes,n,&decoded,&used));
    TEST_ASSERT_EQUAL_UINT(cp,decoded);
    TEST_ASSERT_EQUAL_UINT(n,used);
    TEST_ASSERT_EQUAL_INT(-2,utf8_decode_n(bytes,n-1,&decoded,&used));
  }
}

static void processing(void) {
  char buf[32];
  int order = 9;
  TEST_ASSERT_EQUAL_UINT(2,unicode_normalize_nfc("e\xcc\x81",NULL,0));
  TEST_ASSERT_EQUAL_UINT(3,unicode_normalize_nfd("é",buf,sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("e\xcc\x81",buf);
  TEST_ASSERT_EQUAL_UINT((size_t)-1,unicode_normalize_nfc(NULL,buf,sizeof(buf)));
  TEST_ASSERT_EQUAL_UINT((size_t)-1,unicode_normalize_nfc("é",buf,2));
  TEST_ASSERT_EQUAL_UINT((size_t)-1,unicode_normalize_nfc("\xff",buf,sizeof(buf)));
  TEST_ASSERT_EQUAL_UINT(2,unicode_to_upper("é",buf,sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("É",buf);
  TEST_ASSERT_EQUAL_UINT(2,unicode_to_lower("Σ",buf,sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("σ",buf);
  TEST_ASSERT_EQUAL_UINT(8,unicode_to_title("éCOLE a",NULL,0));
  TEST_ASSERT_EQUAL_UINT((size_t)-1,unicode_to_upper("\xc0",buf,sizeof(buf)));
  TEST_ASSERT_EQUAL_UINT((size_t)-1,unicode_to_lower(NULL,buf,1));
  TEST_ASSERT_TRUE(unicode_is_numeric(0x0661));
  TEST_ASSERT_TRUE(unicode_is_alpha(0x3a9));
  TEST_ASSERT_EQUAL_INT(0,unicode_compare("Straße","STRASSE",true,&order));
  TEST_ASSERT_EQUAL_INT(0,order);
  TEST_ASSERT_EQUAL_INT(0,unicode_compare("É","E\xcc\x81",false,&order));
  TEST_ASSERT_EQUAL_INT(0,order);
  TEST_ASSERT_EQUAL_INT(0,unicode_compare("ação","b",false,&order));
  TEST_ASSERT_TRUE(order < 0);
  TEST_ASSERT_EQUAL_INT(-1,unicode_compare("\xff","a",true,&order));
  TEST_ASSERT_EQUAL_INT(-1,unicode_compare(NULL,"a",true,&order));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(bounded_codec);
  RUN_TEST(render_and_edit);
  RUN_TEST(keyboard);
  RUN_TEST(processing);
  return UNITY_END();
}
