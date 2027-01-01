#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

static volatile int calls, depth, peak_depth;
static volatile sigset_t observed;
static pid_t self;

static void record_mask(int signo) {
  (void)signo;
  sigset_t mask;
  if(sigprocmask(SIG_SETMASK, NULL, &mask) == 0) { observed = mask; }
}

static void signal_again(int signo) {
  depth++;
  if(depth > peak_depth) { peak_depth = depth; }
  record_mask(signo);
  if(++calls == 1) { kill(self, signo); }
  depth--;
}

static int check_reentry(unsigned flags, int explicitly_block_self) {
  sigset_t base = 0, restored;
  sigaddset(&base, SIGPIPE);
  struct sigaction action = {.sa_handler=signal_again, .sa_flags=flags};
  sigaddset(&action.sa_mask, SIGINT);
  if(explicitly_block_self) { sigaddset(&action.sa_mask, SIGTERM); }
  if(sigprocmask(SIG_SETMASK, &base, NULL) || sigaction(SIGTERM, &action, NULL)) { return 0; }

  calls = depth = peak_depth = 0;
  observed = 0;
  int may_nest = (flags & SA_NODEFER) && !explicitly_block_self;
  sigset_t expected = base | action.sa_mask;
  if(!may_nest) { sigaddset(&expected, SIGTERM); }
  if(raise(SIGTERM) != 0) { return 0; }
  return calls == 2 && peak_depth == (may_nest ? 2 : 1) && observed == expected &&
         sigprocmask(SIG_SETMASK, NULL, &restored) == 0 && restored == base;
}

int user_signal_mask_check(void) {
  self = getpid();
  return check_reentry(0, 0) && check_reentry(SA_NODEFER, 0) && check_reentry(SA_NODEFER, 1);
}

int user_sigsuspend_mask_check(void) {
  sigset_t original = 0, temporary = 0, restored;
  sigaddset(&original, SIGALRM);
  sigaddset(&temporary, SIGPIPE);
  struct sigaction action = {.sa_handler=record_mask};
  sigaddset(&action.sa_mask, SIGINT);
  if(sigprocmask(SIG_SETMASK, &original, NULL) || sigaction(SIGALRM, &action, NULL)) { return 0; }
  sigset_t expected = temporary | action.sa_mask;
  sigaddset(&expected, SIGALRM);

  // First unblock an already pending signal, then wait for a timer signal.
  for(int delayed = 0; delayed <= 1; delayed++) {
    observed = 0;
    if(delayed) {
      struct itimerval timer = {.it_value={.tv_usec=30000}};
      if(setitimer(ITIMER_REAL, &timer, NULL)) { return 0; }
    } else if(kill(getpid(), SIGALRM)) { return 0; }
    if(sigsuspend(&temporary) != -1 || errno != EINTR || observed != expected ||
       sigprocmask(SIG_SETMASK, NULL, &restored) || restored != original) { return 0; }
  }
  return 1;
}

extern void signal_fp_clobber(void);
extern int signal_fp_probe(volatile int* delivered, pid_t sender, int signo);
static volatile int fp_inner_done, fp_outer_done;
static int nested_fp_ok;

static void fp_plain_handler(int signo) {
  (void)signo;
  signal_fp_clobber();
  fp_inner_done = 1;
}

static void fp_timer_handler(int signo, siginfo_t* info, void* context) {
  (void)signo;
  signal_fp_clobber();
  fp_inner_done = 0;
  nested_fp_ok = info && context && signal_fp_probe(&fp_inner_done, getpid(), SIGTERM);
  signal_fp_clobber();
  fp_outer_done = 1;
}

volatile unsigned signal_fp_armed;
static pthread_t fp_target;
static void* fp_sender(void* unused) {
  (void)unused;
  while(!__atomic_load_n(&signal_fp_armed, __ATOMIC_ACQUIRE)) usleep(1000);
  int error = pthread_kill(fp_target, SIGTERM);
  if(error) fp_inner_done = 1;
  return (void*)(uintptr_t)error;
}

int user_signal_fp_check(void) {
  struct sigaction plain = {.sa_handler=fp_plain_handler};
  struct sigaction nested = {.sa_sigaction=fp_timer_handler, .sa_flags=SA_SIGINFO | SA_NODEFER};
  if(sigaction(SIGTERM, &plain, NULL) || sigaction(SIGALRM, &nested, NULL)) return 0;
  if(!signal_fp_probe(&fp_inner_done, getpid(), SIGTERM)) return 0;
  struct itimerval timer = {.it_value={.tv_usec=30000}};
  if(setitimer(ITIMER_REAL, &timer, NULL) || !signal_fp_probe(&fp_outer_done, 0, 0) ||
     !nested_fp_ok) return 0;
  pthread_t sender;
  void* error;
  fp_target = pthread_self();
  fp_inner_done = 0;
  __atomic_store_n(&signal_fp_armed, 0, __ATOMIC_RELEASE);
  if(pthread_create(&sender, NULL, fp_sender, NULL)) return 0;
  int ok = signal_fp_probe(&fp_inner_done, 0, 0);
  return !pthread_join(sender, &error) && !error && ok;
}
