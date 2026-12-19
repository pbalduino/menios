#include <errno.h>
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
