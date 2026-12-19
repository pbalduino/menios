#include <stddef.h>
#include <stdint.h>
#include <menios/syscall_user.h>

#define SYS_WRITE   1
#define SYS_OPEN    2
#define SYS_CLOSE   3
#define SYS_DUP2    33
#define SYS_FORK    57
#define SYS_EXECVE  59
#define SYS_SLEEP   35
#define SYS_EXIT    60
#define SYS_WAITPID 61

#define STDIN_FILENO   0
#define STDOUT_FILENO  1
#define STDERR_FILENO  2

#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002

static char env_path[256] = "PATH=/bin:/usr/bin:/usr/local/bin:/sbin:/usr/sbin:/usr/local/sbin";
static char env_home[256] = "HOME=/";
static char env_pwd[256] = "PWD=/";
static char* shell_envp[] = { env_path, env_home, env_pwd, NULL };

static char tty_path_console[] = "/dev/tty0";
static int serial_log = -1;
static char tty_path_serial[] = "/dev/ttyS0";

#ifdef RUN_MALLOC_STRESS
static char stress_path[] = "/bin/malloc_stress";
static char stress_arg_slots[] = "--slots=4096";
static char stress_arg_max_size[] = "--max-size=262144"; /* 256 KiB */
static char stress_arg_target[] = "--target-mb=256";
static char stress_arg_progress[] = "--progress=100";
static char* stress_argv[] = {
  stress_path,
  stress_arg_slots,
  stress_arg_max_size,
  stress_arg_target,
  stress_arg_progress,
  NULL,
};
#endif

static size_t str_len(const char* s) {
  size_t len = 0;
  while(s[len] != '\0') {
    len++;
  }
  return len;
}

static void write_str(int fd, const char* text) {
  if(text == NULL) {
    return;
  }
  __menios_syscall3(SYS_WRITE, fd, (long)text, (long)str_len(text));
}

static void write_log(const char* text) {
  if(serial_log >= 0) { write_str(serial_log, text); }
}

static void write_log_num(const char* prefix, long value) {
  char buffer[64];
  size_t idx = 0;
  while(prefix[idx] != '\0' && idx < sizeof(buffer) - 2) {
    buffer[idx] = prefix[idx];
    idx++;
  }
  if(value == 0) {
    buffer[idx++] = '0';
  } else {
    long temp = value;
    if(temp < 0) {
      buffer[idx++] = '-';
      temp = -temp;
    }
    char digits[32];
    size_t len = 0;
    while(temp > 0 && len < sizeof(digits)) {
      digits[len++] = (char)('0' + (temp % 10));
      temp /= 10;
    }
    while(len > 0 && idx < sizeof(buffer) - 2) {
      buffer[idx++] = digits[--len];
    }
  }
  buffer[idx++] = '\n';
  buffer[idx] = '\0';
  write_log(buffer);
}

static void sleep_us(uint64_t usec) {
  __menios_syscall2(SYS_SLEEP, (long)usec, 0);
}

static void bind_stdio(void) {
  long fd = __menios_syscall3(SYS_OPEN, (long)tty_path_console, O_RDWR, 0);
  if(fd < 0) {
    write_str(STDERR_FILENO, "[init] failed to open /dev/tty0\n");
    write_log_num("[init] tty0 open rc=", fd);
    return;
  }
  write_log("[init] opened /dev/tty0\n");

  for(long target = STDIN_FILENO; target <= STDERR_FILENO; target++) {
    if(fd == target) {
      continue;
    }
    long rc = __menios_syscall2(SYS_DUP2, fd, target);
    if(rc < 0) {
      write_str(STDERR_FILENO, "[init] dup2 failed\n");
      write_log_num("[init] dup2 failed target=", target);
    } else {
      write_log_num("[init] dup2 ok target=", target);
    }
  }

  if(fd > STDERR_FILENO) {
    __menios_syscall1(SYS_CLOSE, fd);
  }
  write_log("[init] tty0 dup complete\n");

  serial_log = __menios_syscall3(SYS_OPEN, (long)tty_path_serial, O_WRONLY | 0x2000 /* O_CLOEXEC */, 0);
  write_log("[init] bind_stdio finished\n");
}

static long exec_program(char* path, char* const argv[]) {
  write_log("[init] exec_program called\n");
  write_log(path);
  write_log("\n");
  return __menios_syscall3(SYS_EXECVE, (long)path, (long)argv, (long)shell_envp);
}

static void run_shell(void) {
#ifdef RUN_MALLOC_STRESS
  write_log("[init] launching malloc_stress test\n");
  write_str(STDOUT_FILENO, "[init] launching malloc_stress\n");
  long rc = exec_program(stress_path, stress_argv);
  write_log_num("[init] exec /bin/malloc_stress rc=", rc);
  if(rc < 0) {
    write_str(STDERR_FILENO, "[init] execve(/bin/malloc_stress) failed\n");
  }
  return;
#else
  static char mosh_path[] = "/bin/mosh";
  static char fallback_path[] = "/bin/user_demo";
  char* mosh_argv[] = { mosh_path, NULL };
  char* fallback_argv[] = { fallback_path, NULL };

  write_log("[init] entering run_shell\n");
  write_str(STDOUT_FILENO, "[init] launching mosh\n");
  write_log("[init] launching mosh\n");
  long rc = exec_program(mosh_path, mosh_argv);
  write_log_num("[init] exec /bin/mosh rc=", rc);
  if(rc < 0) {
    write_str(STDERR_FILENO, "[init] execve(/bin/mosh) failed, falling back to user_demo\n");
    write_log("[init] mosh exec failed\n");
    rc = exec_program(fallback_path, fallback_argv);
    write_log_num("[init] exec /bin/user_demo rc=", rc);
    if(rc < 0) {
      write_str(STDERR_FILENO, "[init] execve(/bin/user_demo) failed\n");
      write_log("[init] fallback exec failed\n");
      __menios_syscall1(SYS_EXIT, 1);
    }
  }
  write_log("[init] run_shell completed\n");
#endif
}

static void confirm_boot_time(void) {
  long pid = __menios_syscall0(SYS_FORK);
  if(pid == 0) {
    static char path[] = "/sbin/tlsclock";
    char* argv[] = {path, "--boot", NULL};
    exec_program(path, argv);
    __menios_syscall1(SYS_EXIT, 1);
  }
  int status = 1;
  if(pid > 0 && __menios_syscall3(SYS_WAITPID, pid, (long)&status, 0) == pid && status == 0) {
    write_log("[init] TLS clock confirmed from host UTC\n");
  } else {
    write_log("[init] TLS clock awaits manual confirmation\n");
  }
}

static void start_configured_cron(void) {
  const char* const tables[] = {"/etc/crontab", "/var/spool/cron/crontabs/root"};
  for(size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i) {
    long fd = __menios_syscall3(SYS_OPEN, (long)tables[i], O_RDONLY, 0);
    if(fd < 0) { continue; }
    __menios_syscall1(SYS_CLOSE, fd);
    long pid = __menios_syscall0(SYS_FORK);
    if(pid == 0) {
      static char path[] = "/usr/sbin/crond";
      char* argv[] = {path, "-n", NULL};
      if(serial_log >= 0) { __menios_syscall2(SYS_DUP2, serial_log, STDERR_FILENO); }
      long rc = exec_program(path, argv);
      write_log_num("[init] cron exec failed rc=", rc);
      __menios_syscall1(SYS_EXIT, 1);
    }
    write_log_num("[init] configured cron fork rc=", pid);
    return;
  }
}

// Network policy is read by /bin/netctl from /etc/network.conf. Init only
// supervises this child; shell respawns never reapply network configuration.
static void supervise_network(long* pid, unsigned* retry_ticks, unsigned* attempts) {
  if(*pid > 0) { return; }
  if(*retry_ticks) { (*retry_ticks)--; return; }
  if(*attempts>=3) {
    if(*pid!=-2) { write_log("[init] network restart budget exhausted; shell remains available\n"); *pid=-2; }
    return;
  }
  (*attempts)++;
  long child=__menios_syscall0(SYS_FORK);
  if(child==0) {
    if(serial_log >= 0) { __menios_syscall2(SYS_DUP2,serial_log,STDOUT_FILENO); }
    static char path[]="/bin/netctl", network[]="network", serve[]="serve";
    char* argv[]={path,network,serve,NULL};
    long rc=exec_program(path,argv);
    write_log_num("[init] network exec failed rc=",rc);
    __menios_syscall1(SYS_EXIT,1);
  }
  if(child>0) { *pid=child; write_log_num("[init] network pid=",child); }
  else { write_log("[init] network fork failed\n"); *retry_ticks=50; }
}

static int reap_children(long shell, long* network, unsigned* retry, int* shell_status) {
  int shell_exited = 0;
  int status;
  long pid;
  while((pid = __menios_syscall3(SYS_WAITPID, -1, (long)&status, 1)) > 0) {
    if(pid == shell) {
      *shell_status = status;
      shell_exited = 1;
    } else if(pid == *network) {
      write_log_num("[init] network exited status=", status);
      *network = -1;
      *retry = 50;
    }
  }
  return shell_exited;
}

void _start(void) {
  bind_stdio();
  confirm_boot_time();
  write_str(STDOUT_FILENO, "[init] meniOS init process online\n");
  write_log("[init] _start entering loop\n");

#ifdef TEMP_DISABLE_SUPERVISION
  write_log("[init] TEMP_DISABLE_SUPERVISION active\n");
  run_shell();
  write_log("[init] shell exited (TEMP_DISABLE_SUPERVISION)\n");
  __menios_syscall1(SYS_EXIT, 0);
#else
  long network_pid=-1; unsigned network_retry=0, network_attempts=0;
  supervise_network(&network_pid,&network_retry,&network_attempts);
  start_configured_cron();
  for(;;) {
    write_log("[init] calling fork\n");
    long pid = __menios_syscall0(SYS_FORK);
    write_log_num("[init] fork rc=", pid);
    if(pid == 0) {
      write_log("[init] child fork branch\n");
      run_shell();
      write_log("[init] child after run_shell\n");
      __menios_syscall1(SYS_EXIT, 1);
    }

    if(pid < 0) {
      reap_children(-1, &network_pid, &network_retry, NULL);
      supervise_network(&network_pid, &network_retry, &network_attempts);
      write_str(STDERR_FILENO, "[init] fork failed\n");
      write_log("[init] fork failed path\n");
      sleep_us(500000);
      continue;
    }

    write_log("[init] parent fork branch\n");

    int status = 0;
    while(!reap_children(pid, &network_pid, &network_retry, &status)) {
      supervise_network(&network_pid, &network_retry, &network_attempts);
      sleep_us(100000);
    }
    write_log_num("[init] waitpid rc=", pid);
    write_log_num("[init] waitpid status=", status);

    write_str(STDOUT_FILENO, "[init] shell exited, restarting\n");
    write_log("[init] restarting shell\n");
    sleep_us(250000);
  }
#endif
}
