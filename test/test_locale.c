#include "unity.h"
#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) { setlocale(LC_ALL,"C"); }
void tearDown(void) {}

static void switch_and_restore(void) {
  TEST_ASSERT_NOT_NULL(setlocale(LC_TIME,"pt_BR.utf8"));
  TEST_ASSERT_EQUAL_STRING("março",nl_langinfo(MON_3));
  TEST_ASSERT_EQUAL_STRING(".",nl_langinfo(RADIXCHAR));
  char mixed[96];
  strcpy(mixed,setlocale(LC_ALL,NULL));
  TEST_ASSERT_NULL(setlocale(LC_ALL,"C;C;C"));
  TEST_ASSERT_NULL(setlocale(LC_ALL,"C;C;unknown;C;C;C"));
  TEST_ASSERT_EQUAL_STRING(mixed,setlocale(LC_ALL,NULL));
  TEST_ASSERT_NOT_NULL(setlocale(LC_ALL,"en_US"));
  TEST_ASSERT_EQUAL_STRING("March",nl_langinfo(MON_3));
  TEST_ASSERT_NOT_NULL(setlocale(LC_ALL,mixed));
  TEST_ASSERT_EQUAL_STRING("março",nl_langinfo(MON_3));
  TEST_ASSERT_NULL(setlocale(LC_ALL,"pt_BR.latin1"));
  TEST_ASSERT_NULL(setlocale(-1,"C"));
}

static void environment_categories(void) {
  unsetenv("LC_ALL");
  setenv("LANG","pt_BR",1);
  setenv("LC_TIME","en_US",1);
  setenv("LC_NUMERIC","es_ES.utf8",1);
  TEST_ASSERT_NOT_NULL(setlocale(LC_ALL,""));
  TEST_ASSERT_EQUAL_STRING("%m/%d/%Y",nl_langinfo(D_FMT));
  TEST_ASSERT_EQUAL_STRING("%I:%M:%S %p",nl_langinfo(T_FMT));
  TEST_ASSERT_EQUAL_STRING("AM",nl_langinfo(AM_STR));
  TEST_ASSERT_EQUAL_STRING(".",nl_langinfo(THOUSEP));
  TEST_ASSERT_EQUAL_STRING("^[sS]",nl_langinfo(YESEXPR));
  TEST_ASSERT_EQUAL_STRING("^[nN]",nl_langinfo(NOEXPR));
  setenv("LC_ALL","C",1);
  TEST_ASSERT_EQUAL_STRING("C",setlocale(LC_ALL,""));
  TEST_ASSERT_EQUAL_STRING("Permission denied",strerror(EACCES));
  unsetenv("LC_ALL");
  unsetenv("LC_TIME");
  unsetenv("LC_NUMERIC");
  unsetenv("LANG");
}

static void independent_selections(void) {
  locale_t loc=newlocale(LC_MONETARY_MASK,"es_ES",NULL);
  TEST_ASSERT_NOT_NULL(loc);
  TEST_ASSERT_EQUAL_PTR(LC_GLOBAL_LOCALE,uselocale(loc));
  TEST_ASSERT_EQUAL_STRING("€",localeconv()->currency_symbol);
  TEST_ASSERT_EQUAL_STRING(".",localeconv()->decimal_point);
  TEST_ASSERT_NULL(newlocale(LC_NUMERIC_MASK,"xx",loc));
  locale_t copy=duplocale(loc);
  TEST_ASSERT_NOT_NULL(copy);
  TEST_ASSERT_EQUAL_PTR(copy,newlocale(LC_NUMERIC_MASK,"pt_BR",copy));
  TEST_ASSERT_EQUAL_STRING(",",nl_langinfo_l(RADIXCHAR,copy));
  TEST_ASSERT_EQUAL_STRING(".",nl_langinfo(RADIXCHAR));
  TEST_ASSERT_NOT_NULL(setlocale(LC_ALL,"pt_BR"));
  TEST_ASSERT_EQUAL_STRING("€",localeconv()->currency_symbol);
  TEST_ASSERT_EQUAL_PTR(loc,uselocale(LC_GLOBAL_LOCALE));
  TEST_ASSERT_EQUAL_STRING("R$",localeconv()->currency_symbol);
  freelocale(loc);
  freelocale(copy);
}

static void catalog_metadata(void) {
  TEST_ASSERT_NOT_NULL(setlocale(LC_ALL,"es_ES"));
  TEST_ASSERT_EQUAL_STRING("UTF-8",nl_langinfo(CODESET));
  TEST_ASSERT_EQUAL_STRING("p. m.",nl_langinfo(PM_STR));
  TEST_ASSERT_EQUAL_STRING("domingo",nl_langinfo(DAY_1));
  TEST_ASSERT_EQUAL_STRING("dic",nl_langinfo(ABMON_12));
  TEST_ASSERT_EQUAL_STRING("+€",nl_langinfo(CRNCYSTR));
  TEST_ASSERT_EQUAL_STRING("",nl_langinfo(999));
  TEST_ASSERT_EQUAL_STRING("Permiso denegado",strerror(EACCES));
}

static void collating_keys(void) {
  const char *words[]={"","a","A","á","a\xcc\x81","n","nz","ñ","n\xcc\x83","o","Straße","strasse","🍌"};
  const size_t count=sizeof(words)/sizeof(*words);
  const char *languages[]={"C","pt_BR","en_US","es_ES"};
  for(size_t l=0;l<4;++l) {
    TEST_ASSERT_NOT_NULL(setlocale(LC_COLLATE,languages[l]));
    for(size_t i=0;i<count;++i) {
      char key[128], cut[2]={'?','!'};
      size_t n=strxfrm(key,words[i],sizeof(key));
      TEST_ASSERT_EQUAL_UINT(n,strxfrm(NULL,words[i],0));
      TEST_ASSERT_EQUAL_UINT(n,strlen(key));
      TEST_ASSERT_EQUAL_UINT(n,strxfrm(cut,words[i],1));
      TEST_ASSERT_EQUAL_CHAR('!',cut[1]);
      for(size_t j=0;j<count;++j) {
        char other[128];
        strxfrm(other,words[j],sizeof(other));
        int cmp=strcoll(words[i],words[j]), expected=strcmp(key,other);
        TEST_ASSERT_TRUE((cmp>0)-(cmp<0)==(expected>0)-(expected<0));
      }
    }
  }
  char bad[8];
  TEST_ASSERT_EQUAL_UINT((size_t)-1,strxfrm(bad,"\xff",sizeof(bad)));
  TEST_ASSERT_EQUAL_INT(EILSEQ,errno);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(switch_and_restore);
  RUN_TEST(environment_categories);
  RUN_TEST(independent_selections);
  RUN_TEST(catalog_metadata);
  RUN_TEST(collating_keys);
  return UNITY_END();
}
