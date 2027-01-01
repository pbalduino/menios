#include <kernel/arch/x86_64/uaccess.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_exact_transfer_context(void) {
  int task = 0;
  const uintptr_t src = 0x1000, dst = 0xffff900000001000ull;
  x86_copy_window_t w = {.user_start=src, .kernel_start=dst, .length=16, .root=4096, .actor=&task};
  TEST_ASSERT_TRUE(x86_copy_fault_matches(&w,src+8,0,4096,&task,src+8,dst+8,8));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src+7,0,4096,&task,src+8,dst+8,8));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src+8,0,8192,&task,src+8,dst+8,8));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src+8,0,4096,NULL,src+8,dst+8,8));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src+8,0,4096,&task,src+8,dst+7,8));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,dst+8,0,4096,&task,src+8,dst+8,8));
  for(unsigned bit=1; bit<32; ++bit)
    TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src+8,1ull<<bit,4096,&task,src+8,dst+8,8));
  w.to_user = true;
  TEST_ASSERT_TRUE(x86_copy_fault_matches(&w,src,3,4096,&task,dst,src,16));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src,1,4096,&task,dst,src,16));
  TEST_ASSERT_FALSE(x86_copy_fault_matches(&w,src,3,4096,&task,dst,src,0));
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_exact_transfer_context);
  return UNITY_END();
}
