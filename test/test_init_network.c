#include <unity.h>
#include <stdarg.h>
#define _start init_test_entry
#include "../src/usermode/init.c"
#undef _start
static unsigned forks, waits;
static long next_pid;
static long child_exited;
long syscall(long number, ...) {
  va_list args; va_start(args,number); long result=0;
  if(number==SYS_FORK) { forks++; result=next_pid; }
  else if(number==SYS_WAITPID) {
    waits++; long pid=va_arg(args,long); int* status=(int*)va_arg(args,long); long options=va_arg(args,long);
    TEST_ASSERT_EQUAL_INT(1,options);
    if(child_exited) { TEST_ASSERT_EQUAL_INT(-1,pid); *status=256; result=child_exited; child_exited=0; }
  }
  va_end(args); return result;
}
void setUp(void) { forks=waits=0; next_pid=10; child_exited=0; }
void tearDown(void) {}
static void test_live_network_is_not_restarted(void) {
  long pid=-1; unsigned retry=0,attempts=0;
  supervise_network(&pid,&retry,&attempts);
  TEST_ASSERT_EQUAL_INT(10,pid); TEST_ASSERT_EQUAL_UINT(1,forks);
  for(unsigned i=0;i<100;i++) { reap_children(-1,&pid,&retry,NULL); supervise_network(&pid,&retry,&attempts); }
  TEST_ASSERT_EQUAL_UINT(1,forks); TEST_ASSERT_EQUAL_UINT(100,waits);
}
static void test_network_crash_retries_are_delayed_and_bounded(void) {
  long pid=-1; unsigned retry=0,attempts=0;
  supervise_network(&pid,&retry,&attempts);
  for(unsigned round=0;round<3;round++) {
    child_exited=pid; next_pid++;
    reap_children(-1,&pid,&retry,NULL);
    supervise_network(&pid,&retry,&attempts);
    TEST_ASSERT_TRUE(pid<0);
    unsigned before=forks;
    for(unsigned tick=0;tick<49;tick++) { supervise_network(&pid,&retry,&attempts); }
    TEST_ASSERT_EQUAL_UINT(before,forks);
    supervise_network(&pid,&retry,&attempts);
  }
  TEST_ASSERT_EQUAL_UINT(3,forks); TEST_ASSERT_EQUAL_UINT(3,attempts);
  for(unsigned tick=0;tick<100;tick++) { supervise_network(&pid,&retry,&attempts); }
  TEST_ASSERT_EQUAL_UINT(3,forks);
}
int main(void) {
  UNITY_BEGIN(); RUN_TEST(test_live_network_is_not_restarted);
  RUN_TEST(test_network_crash_retries_are_delayed_and_bounded); return UNITY_END();
}
