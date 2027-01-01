#include <errno.h>
#include <string.h>

#include <unity.h>

#include <kernel/signal.h>
#include <kernel/proc.h>
#include <kernel/syscall.h>
#include <menios/signal_frame.h>
#include <sys/wait.h>

static proc_info_t proc;
static proc_info_t parent;

void setUp(void) {
  memset(&proc, 0, sizeof(proc));
  memset(&parent, 0, sizeof(parent));
  proc_signal_state_initialize(&proc);
  proc_signal_state_initialize(&parent);
  proc.user_mode = true;
  parent.user_mode = true;
  proc.quantum_us = 1000;
  parent.quantum_us = 1000;
}

void tearDown(void) {
  current = NULL;
}

void test_signal_enqueue_and_dequeue(void) {
  TEST_ASSERT_FALSE(proc_signal_pending(&proc));
  proc_signal_enqueue(&proc, SIGINT);
  TEST_ASSERT_TRUE(proc_signal_pending(&proc));
  int signo = proc_signal_dequeue(&proc);
  TEST_ASSERT_EQUAL_INT(SIGINT, signo);
  TEST_ASSERT_FALSE(proc_signal_pending(&proc));
}

void test_blocked_signal_stays_pending(void) {
  proc_signal_enqueue(&proc, SIGINT);
  proc_signal_set_blocked(&proc, sigbit(SIGINT));
  TEST_ASSERT_TRUE(proc_signal_pending(&proc));
  TEST_ASSERT_EQUAL_INT(-1, proc_signal_dequeue(&proc));
  proc_signal_set_blocked(&proc, 0);
  TEST_ASSERT_EQUAL_INT(SIGINT, proc_signal_dequeue(&proc));
}

void test_signal_state_copy_inherits_handlers(void) {
  parent.signal_blocked = sigbit(SIGTERM);
  parent.signal_actions[SIGTERM].sa_handler = (sighandler_t)0x1234;
  proc_signal_state_copy(&proc, &parent);
  TEST_ASSERT_EQUAL_UINT32(sigbit(SIGTERM), proc.signal_blocked);
  TEST_ASSERT_EQUAL_PTR(parent.signal_actions[SIGTERM].sa_handler, proc.signal_actions[SIGTERM].sa_handler);
  TEST_ASSERT_EQUAL_UINT32(parent.signal_actions[SIGTERM].sa_mask, proc.signal_actions[SIGTERM].sa_mask);
  TEST_ASSERT_FALSE(proc_signal_pending(&proc));
}

void test_signal_configure_action_sets_handler(void) {
  struct sigaction action = {
    .sa_handler = (sighandler_t)0x1234,
    .sa_mask = sigbit(SIGINT),
    .sa_flags = 0
  };

  struct sigaction previous = {0};
  int rc = proc_signal_configure_action(&proc, SIGTERM, &action, &previous);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_EQUAL_PTR(SIG_DFL, previous.sa_handler);
  TEST_ASSERT_EQUAL_PTR(action.sa_handler, proc.signal_actions[SIGTERM].sa_handler);
  TEST_ASSERT_EQUAL_UINT32(sigbit(SIGINT), proc.signal_actions[SIGTERM].sa_mask);
}

void test_exec_resets_caught_handlers_and_preserves_ignored_signals_and_masks(void) {
  proc.signal_actions[SIGINT].sa_handler = (sighandler_t)0x1234;
  proc.signal_actions[SIGINT].sa_restorer = (void (*)(void))0x5678;
  proc.signal_actions[SIGINT].sa_mask = sigbit(SIGTERM);
  proc.signal_actions[SIGINT].sa_flags = SA_RESTART;
  proc.signal_actions[SIGTERM].sa_handler = SIG_IGN;
  proc.signal_blocked = sigbit(SIGTERM);
  proc.signal_pending = sigbit(SIGINT);

  proc_signal_reset_on_exec(&proc);

  TEST_ASSERT_EQUAL_PTR(SIG_DFL, proc.signal_actions[SIGINT].sa_handler);
  TEST_ASSERT_NULL(proc.signal_actions[SIGINT].sa_restorer);
  TEST_ASSERT_EQUAL_UINT32(0, proc.signal_actions[SIGINT].sa_mask);
  TEST_ASSERT_EQUAL_INT(0, proc.signal_actions[SIGINT].sa_flags);
  TEST_ASSERT_EQUAL_PTR(SIG_IGN, proc.signal_actions[SIGTERM].sa_handler);
  TEST_ASSERT_EQUAL_UINT32(sigbit(SIGTERM), proc.signal_blocked);
  TEST_ASSERT_EQUAL_UINT32(sigbit(SIGINT), proc.signal_pending);
}

void test_signal_configure_action_rejects_sigkill_override(void) {
  struct sigaction action = {
    .sa_handler = (sighandler_t)0x1234,
    .sa_mask = 0,
    .sa_flags = 0
  };

  int rc = proc_signal_configure_action(&proc, SIGKILL, &action, NULL);
  TEST_ASSERT_EQUAL_INT(-EINVAL, rc);
}

void test_signal_configure_action_rejects_sigstop_override(void) {
  struct sigaction action = {
    .sa_handler = (sighandler_t)0x1234,
    .sa_mask = 0,
    .sa_flags = 0
  };

  int rc = proc_signal_configure_action(&proc, SIGSTOP, &action, NULL);
  TEST_ASSERT_EQUAL_INT(-EINVAL, rc);
}

void test_signal_modify_mask_blocks_and_unblocks(void) {
  uint32_t previous = 0;
  int rc = proc_signal_modify_mask(&proc, SIG_BLOCK, sigbit(SIGINT), &previous);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_EQUAL_UINT32(0, previous);
  TEST_ASSERT_TRUE(proc.signal_blocked & sigbit(SIGINT));

  rc = proc_signal_modify_mask(&proc, SIG_UNBLOCK, sigbit(SIGINT), &previous);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_EQUAL_UINT32(sigbit(SIGINT), previous);
  TEST_ASSERT_EQUAL_UINT32(0, proc.signal_blocked);

  rc = proc_signal_modify_mask(&proc, SIG_BLOCK, sigbit(SIGSTOP), &previous);
  TEST_ASSERT_EQUAL_INT(0, rc);
  TEST_ASSERT_EQUAL_UINT32(0, proc.signal_blocked & sigbit(SIGSTOP));
}

void test_signal_send_validates_signo(void) {
  int rc = proc_signal_send(&proc, 0);
  TEST_ASSERT_EQUAL_INT(-EINVAL, rc);
}

static void check_handler_stack(bool with_info, size_t offset) {
  uint8_t storage[1536] __attribute__((aligned(16)));
  memset(storage, 0xa5, sizeof(storage));
  uintptr_t top = (uintptr_t)storage + sizeof(storage) - offset;
  cpu_state_t frame = {.rsp=top, .rip=0x1234};
  current = &proc;
  proc_signal_state_initialize(&proc);
  proc.pid = 42;
  struct sigaction action = {.sa_handler=(sighandler_t)0x2340, .sa_restorer=(sigrestorer_t)0x3450,
                             .sa_flags=with_info ? SA_SIGINFO : 0};
  proc.signal_actions[SIGTERM] = action;
  proc_signal_enqueue(&proc, SIGTERM);
  TEST_ASSERT_EQUAL_INT(PROC_SIGNAL_DELIVERY_HANDLED, proc_signal_handle_pending(&proc, &frame, true));

  TEST_ASSERT_TRUE(frame.rsp >= (uintptr_t)storage);
  TEST_ASSERT_TRUE(frame.rsp + sizeof(uint64_t) + sizeof(menios_signal_frame_t) <= top - 128);
  TEST_ASSERT_EQUAL_UINT64(8, frame.rsp % 16);
  TEST_ASSERT_EQUAL_UINT64((uintptr_t)action.sa_restorer, *(uint64_t*)frame.rsp);
  TEST_ASSERT_EQUAL_UINT64((uintptr_t)action.sa_handler, frame.rip);
  TEST_ASSERT_EQUAL_UINT64(SIGTERM, frame.rdi);
  menios_signal_frame_t* saved = (menios_signal_frame_t*)(frame.rsp + sizeof(uint64_t));
  TEST_ASSERT_EQUAL_UINT64(top, saved->context.rsp);
  TEST_ASSERT_EQUAL_UINT64(0x1234, saved->context.rip);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(-EINTR), saved->context.rax);
  TEST_ASSERT_EQUAL_INT(SIGTERM, saved->signo);
  if(with_info) {
    TEST_ASSERT_EQUAL_UINT64((uintptr_t)saved, frame.rdx);
    TEST_ASSERT_TRUE(frame.rsi >= (uintptr_t)(saved + 1));
    TEST_ASSERT_TRUE(frame.rsi + sizeof(siginfo_t) <= top - 128);
    siginfo_t* info = (siginfo_t*)frame.rsi;
    TEST_ASSERT_EQUAL_INT(SIGTERM, info->si_signo);
    TEST_ASSERT_EQUAL_INT(proc.pid, info->si_pid);
  } else {
    TEST_ASSERT_EQUAL_UINT64(0, frame.rsi);
    TEST_ASSERT_EQUAL_UINT64(0, frame.rdx);
  }
  TEST_ASSERT_EACH_EQUAL_UINT8(0xa5, (const void*)(top - 128), 128);
}

void test_signal_handle_pending_invokes_handler(void) {
  for(size_t offset = 0; offset < 16; offset++) {
    check_handler_stack(false, offset);
    check_handler_stack(true, offset);
  }
}

static void check_handler_mask(unsigned flags, sigset_t action_mask, bool masked_wait,
                               sigset_t expected_additions) {
  uint8_t storage[1536] __attribute__((aligned(16)));
  cpu_state_t frame = {.rsp=(uintptr_t)(storage + sizeof(storage)), .rip=0x1234};
  current = &proc;
  proc_signal_state_initialize(&proc);
  proc_signal_set_blocked(&proc, sigbit(SIGPIPE));
  proc.signal_actions[SIGTERM] = (struct sigaction){
    .sa_handler=(sighandler_t)0x2340, .sa_restorer=(sigrestorer_t)0x3450,
    .sa_flags=flags, .sa_mask=action_mask | sigbit(SIGKILL) | sigbit(SIGSTOP)
  };
  proc.masked_wait_interrupted = masked_wait;
  proc.masked_wait_oldmask = sigbit(SIGALRM);
  proc_signal_enqueue(&proc, SIGTERM);
  TEST_ASSERT_EQUAL_INT(PROC_SIGNAL_DELIVERY_HANDLED, proc_signal_handle_pending(&proc, &frame, true));
  menios_signal_frame_t* saved = (menios_signal_frame_t*)(frame.rsp + sizeof(uint64_t));
  TEST_ASSERT_EQUAL_UINT64(masked_wait ? sigbit(SIGALRM) : sigbit(SIGPIPE), saved->signal_mask);
  TEST_ASSERT_EQUAL_UINT32(sigbit(SIGPIPE) | expected_additions, proc.signal_blocked);
  TEST_ASSERT_FALSE(proc.masked_wait_interrupted);
}

static void test_caught_signal_mask(void) {
  sigset_t both = sigbit(SIGTERM) | sigbit(SIGINT);
  check_handler_mask(0, sigbit(SIGINT), false, both);
  check_handler_mask(SA_NODEFER, sigbit(SIGINT), false, sigbit(SIGINT));
  check_handler_mask(SA_NODEFER, both, false, both);
  check_handler_mask(0, sigbit(SIGINT), true, both);
}

void test_signal_handle_pending_honors_block_mask(void) {
  cpu_state_t frame;
  memset(&frame, 0, sizeof(frame));

  proc_signal_enqueue(&proc, SIGINT);
  proc_signal_set_blocked(&proc, sigbit(SIGINT));

  proc_signal_delivery_t result = proc_signal_handle_pending(&proc, &frame, true);

  TEST_ASSERT_EQUAL_INT(PROC_SIGNAL_DELIVERY_NONE, result);
  TEST_ASSERT_TRUE(proc_signal_pending(&proc));
}

void test_signal_handle_pending_default_terminates(void) {
  cpu_state_t frame;
  memset(&frame, 0, sizeof(frame));
  current = &proc;
  proc.state = PROC_STATE_RUNNING;

  proc_signal_enqueue(&proc, SIGTERM);

  proc_signal_delivery_t result = proc_signal_handle_pending(&proc, &frame, true);

  TEST_ASSERT_EQUAL_INT(PROC_SIGNAL_DELIVERY_TERMINATED, result);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_ZOMBIE, proc.state);
  TEST_ASSERT_EQUAL_INT(SIGTERM & 0x7f, proc.exit_code);
}

void test_signal_handle_pending_default_stops_process(void) {
  cpu_state_t frame;
  memset(&frame, 0, sizeof(frame));
  current = &proc;
  proc.state = PROC_STATE_RUNNING;
  proc.quantum_us = 1000;

  proc_signal_enqueue(&proc, SIGSTOP);

  proc_signal_delivery_t result = proc_signal_handle_pending(&proc, &frame, true);

  TEST_ASSERT_EQUAL_INT(PROC_SIGNAL_DELIVERY_STOPPED, result);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_STOPPED, proc.state);
  TEST_ASSERT_TRUE(proc.stop_status_pending);
  TEST_ASSERT_EQUAL_INT(((SIGSTOP & 0x7f) << 8) | 0x7f, proc.stop_status);
}

void test_signal_handle_pending_default_continues_process(void) {
  cpu_state_t frame;
  memset(&frame, 0, sizeof(frame));
  current = &proc;
  proc.state = PROC_STATE_STOPPED;
  proc.quantum_us = 1000;
  proc.stop_status_pending = true;
  proc.stopped = true;

  proc_signal_enqueue(&proc, SIGCONT);

  proc_signal_delivery_t result = proc_signal_handle_pending(&proc, &frame, true);

  TEST_ASSERT_EQUAL_INT(PROC_SIGNAL_DELIVERY_HANDLED, result);
  TEST_ASSERT_FALSE(proc.stopped);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_READY, proc.state);
  TEST_ASSERT_FALSE(proc.stop_status_pending);
  TEST_ASSERT_TRUE(proc.continued_pending);
  TEST_ASSERT_EQUAL_INT(0xffff, proc.continue_status);
}

void test_proc_waitpid_reports_stop_status(void) {
  proc_info_t child;
  memset(&child, 0, sizeof(child));
  proc_signal_state_initialize(&child);
  child.pid = 1234;
  child.state = PROC_STATE_STOPPED;
  child.stop_status = ((SIGTSTP & 0x7f) << 8) | 0x7f;
  child.stop_status_pending = true;
  child.quantum_us = 1000;

  parent.first_child = &child;
  parent.children_count = 1;

  int status = 0;
  int result = proc_waitpid(&parent, child.pid, WUNTRACED, &status);

  TEST_ASSERT_EQUAL_INT(child.pid, result);
  TEST_ASSERT_EQUAL_INT(child.stop_status, status);
  TEST_ASSERT_FALSE(child.stop_status_pending);
}

void test_signal_send_continues_stopped_process_even_when_blocked_or_ignored(void) {
  proc.state = PROC_STATE_STOPPED;
  proc.stopped = true;
  proc.signal_blocked = sigbit(SIGCONT);
  proc.signal_actions[SIGCONT].sa_handler = SIG_IGN;
  proc_signal_enqueue(&proc, SIGTSTP);
  TEST_ASSERT_EQUAL_INT(0, proc_signal_send(&proc, SIGCONT));
  TEST_ASSERT_EQUAL_INT(PROC_STATE_READY, proc.state);
  TEST_ASSERT_FALSE(proc.stopped);
  TEST_ASSERT_TRUE(proc.continued_pending);
  TEST_ASSERT_FALSE(proc.signal_pending & sigbit(SIGTSTP));
  TEST_ASSERT_TRUE(proc.signal_pending & sigbit(SIGCONT));
  proc_signal_send(&proc, SIGSTOP);
  TEST_ASSERT_FALSE(proc.signal_pending & sigbit(SIGCONT));
}

void test_proc_waitpid_reports_continued_status(void) {
  proc_info_t child;
  memset(&child, 0, sizeof(child));
  proc_signal_state_initialize(&child);
  child.pid = 4321;
  child.state = PROC_STATE_READY;
  child.continue_status = 0xffff;
  child.continued_pending = true;
  child.quantum_us = 1000;

  parent.first_child = &child;
  parent.children_count = 1;

  int status = 0;
  int result = proc_waitpid(&parent, child.pid, WCONTINUED, &status);

  TEST_ASSERT_EQUAL_INT(child.pid, result);
  TEST_ASSERT_EQUAL_INT(0xffff, status);
  TEST_ASSERT_FALSE(child.continued_pending);
}

void test_waitpid_nonblocking_keeps_caller_runnable(void) {
  proc_info_t child = { .pid = 1234, .state = PROC_STATE_STOPPED };
  proc.first_child = &child;
  proc.state = PROC_STATE_RUNNING;
  current = &proc;
  syscall_initialize();
  for(unsigned i = 0; i < 2; i++) {
    syscall_frame_t frame = { .rax = SYS_WAITPID, .rdi = child.pid,
                              .rdx = WNOHANG | WUNTRACED | WCONTINUED };
    syscall_dispatch(&frame);
    TEST_ASSERT_EQUAL_INT64(0, frame.rax);
    TEST_ASSERT_EQUAL_INT(PROC_STATE_RUNNING, proc.state);
    TEST_ASSERT_FALSE(proc.waitpid_waiting);
    TEST_ASSERT_EQUAL_INT(-1, proc.waitpid_target);
    child.state = PROC_STATE_RUNNING;
  }
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_waitpid_nonblocking_keeps_caller_runnable);
  RUN_TEST(test_signal_enqueue_and_dequeue);
  RUN_TEST(test_blocked_signal_stays_pending);
  RUN_TEST(test_signal_state_copy_inherits_handlers);
  RUN_TEST(test_exec_resets_caught_handlers_and_preserves_ignored_signals_and_masks);
  RUN_TEST(test_signal_configure_action_sets_handler);
  RUN_TEST(test_signal_configure_action_rejects_sigkill_override);
  RUN_TEST(test_signal_configure_action_rejects_sigstop_override);
  RUN_TEST(test_signal_modify_mask_blocks_and_unblocks);
  RUN_TEST(test_signal_send_validates_signo);
  RUN_TEST(test_signal_handle_pending_invokes_handler);
  RUN_TEST(test_caught_signal_mask);
  RUN_TEST(test_signal_handle_pending_honors_block_mask);
  RUN_TEST(test_signal_handle_pending_default_terminates);
  RUN_TEST(test_signal_handle_pending_default_stops_process);
  RUN_TEST(test_signal_handle_pending_default_continues_process);
  RUN_TEST(test_signal_send_continues_stopped_process_even_when_blocked_or_ignored);
  RUN_TEST(test_proc_waitpid_reports_stop_status);
  RUN_TEST(test_proc_waitpid_reports_continued_status);
  return UNITY_END();
}
