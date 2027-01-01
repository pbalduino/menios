// Guest-side assertions and isolated workspace for scripts/shell_validation.mosh.
#include <errno.h>
#include <fcntl.h>
#include <menios/pointer.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <time.h>

static const char* fixtures[] = { "state", "out", "err", "input", "append", "empty", "child.mosh" };
static unsigned passed, failed, finished;

static int state_io(int save) {
  const char* dir = getenv("SHELL_TEST_PREFIX");
  char path[256];
  if(!dir || snprintf(path, sizeof(path), "%s-state", dir) >= (int)sizeof(path)) { return -1; }
  int fd = open(path, save ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0600);
  if(fd < 0) { return -1; }
  unsigned counts[3] = { passed, failed, finished };
  ssize_t rc = save ? write(fd, counts, sizeof(counts)) : read(fd, counts, sizeof(counts));
  close(fd);
  if(rc != sizeof(counts)) { return -1; }
  passed = counts[0]; failed = counts[1]; finished = counts[2];
  return 0;
}

// The QEMU harness injects one movement after both readers have subscribed.
static int pointer_readers(void) {
  struct pollfd readers[2];
  menios_pointer_record_t record[2];
  for (size_t i = 0; i < 2; ++i) {
    readers[i] = (struct pollfd){.fd = open("/dev/mouse0", O_RDONLY), .events = POLLIN};
    if (readers[i].fd < 0 || ioctl(readers[i].fd, MENIOS_POINTER_SUBSCRIBE, NULL) < 0) return 1;
  }
  puts("pointer readers ready");
  fflush(stdout);
  for (size_t i = 0; i < 2; ++i) {
    if (poll(&readers[i], 1, 10000) != 1 ||
        read(readers[i].fd, &record[i], sizeof(record[i])) != sizeof(record[i])) return 1;
  }
  close(readers[1].fd);
  if (!record[0].id || record[0].kind != MENIOS_POINTER_MOTION ||
      record[0].event.x != 3 || record[0].event.y != -2 ||
      memcmp(record, record + 1, sizeof(record[0]))) return 1;
  puts("pointer buttons ready");
  fflush(stdout);
  int button = 0, wheel = 0;
  while (!button || !wheel) {
    if (poll(readers, 1, 10000) != 1 ||
        read(readers[0].fd, &record[1], sizeof(record[1])) != sizeof(record[1]) ||
        record[1].id != record[0].id) return 1;
    button |= record[1].event.buttons & 1;
    wheel += record[1].event.wheel;
  }
  close(readers[0].fd);
  return wheel != 1;
}

static void caught(int signo) { (void)signo; }

static int exec_signals(int child) {
  struct sigaction action;
  sigset_t mask, pending;
  if(child) {
    if(sigaction(SIGTERM, NULL, &action) || action.sa_handler != SIG_DFL || action.sa_restorer != NULL) { return 1; }
    if(sigaction(SIGALRM, NULL, &action) || action.sa_handler != SIG_IGN) { return 2; }
    if(sigprocmask(SIG_BLOCK, NULL, &mask) || !sigismember(&mask, SIGTERM)) { return 3; }
    if(sigpending(&pending) || !sigismember(&pending, SIGTERM)) { return 4; }
    return 0;
  }
  pid_t pid = fork();
  if(pid < 0) { return 1; }
  if(pid == 0) {
    memset(&action, 0, sizeof(action));
    action.sa_handler = caught;
    if(sigaction(SIGTERM, &action, NULL)) { _exit(10); }
    action.sa_handler = SIG_IGN;
    if(sigaction(SIGALRM, &action, NULL)) { _exit(11); }
    sigemptyset(&mask); sigaddset(&mask, SIGTERM);
    if(sigprocmask(SIG_BLOCK, &mask, NULL) || kill(getpid(), SIGTERM)) { _exit(12); }
    char* args[] = { "/bin/shell_check", "exec-child", NULL };
    char* env[] = { "PATH=/bin", NULL };
    if(execve("/missing-exec-image", args, env) != -1) { _exit(13); }
    if(sigaction(SIGTERM, NULL, &action) || action.sa_handler != caught) { _exit(14); }
    if(sigprocmask(SIG_BLOCK, NULL, &mask) || !sigismember(&mask, SIGTERM)) { _exit(15); }
    if(sigpending(&pending) || !sigismember(&pending, SIGTERM)) { _exit(16); }
    execve(args[0], args, env);
    _exit(17);
  }
  int status;
  if(waitpid(pid, &status, 0) != pid) { return 1; }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

/* Probe ownership through the actual editor, signal delivery and scheduler. */
static int wait_editor_claim(void) {
  for(int tries = 0; tries < 100; tries++) {
    if(ioctl(0, MENIOS_TTY_CLAIM, NULL) < 0) { return errno == EBUSY ? 0 : -1; }
    ioctl(0, MENIOS_TTY_RELEASE, NULL);
    usleep(100000);
  }
  return -1;
}

static int moe_signals(void) {
  for(int pass = 0; pass < 3; pass++) {
    pid_t pid = fork();
    if(pid < 0) { return 1; }
    if(pid == 0) {
      char* args[] = { "/bin/moe", "/home/moetest", NULL };
      char* env[] = { "PATH=/bin", NULL };
      execve(args[0], args, env);
      _exit(127);
    }
    int status = 0, failed = wait_editor_claim();
    if(!failed && pass < 2) {
      failed = kill(pid, pass == 0 ? SIGTSTP : SIGSTOP);
      if(!failed) {
        failed = waitpid(pid, &status, WUNTRACED) != pid || !WIFSTOPPED(status);
      }
      if(!failed) {
        failed = ioctl(0, MENIOS_TTY_CLAIM, NULL);
        ioctl(0, MENIOS_TTY_RELEASE, NULL);
      }
      if(!failed) { failed = kill(pid, SIGCONT); }
      if(!failed) { failed = wait_editor_claim(); }
    }
    kill(pid, failed || pass == 2 ? SIGKILL : SIGTERM);
    if(waitpid(pid, &status, 0) != pid) { failed = 1; }
    if(!failed && pass < 2 && (!WIFEXITED(status) || WEXITSTATUS(status) != 128 + SIGTERM)) { failed = 1; }
    if(ioctl(0, MENIOS_TTY_CLAIM, NULL) < 0) { failed = 1; }
    ioctl(0, MENIOS_TTY_RELEASE, NULL);
    if(failed) { fprintf(stderr, "moe signals FAILED: pass %d\n", pass); return 1; }
  }
  puts("MOE SIGNALS PASS");
  return 0;
}

static int kill_utility(void) {
  pid_t target = fork();
  if(target < 0) { return 1; }
  if(target == 0) {
    for(;;) { sleep(1); }
  }
  pid_t killer = fork();
  if(killer == 0) {
    char number[32];
    snprintf(number, sizeof(number), "%d", (int)target);
    char* args[] = { "/bin/kill", number, "0", NULL };
    char* env[] = { "PATH=/bin", NULL };
    execve(args[0], args, env);
    _exit(127);
  }
  int status = 0;
  int ok = killer > 0 && waitpid(killer, &status, 0) == killer && WIFEXITED(status) && WEXITSTATUS(status) == 0;
  if(!ok) { kill(target, SIGKILL); }
  if(waitpid(target, &status, 0) != target) { return 1; }
  return ok && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
}

static int devices(void) {
  static unsigned char buffer[65538];
  const size_t sizes[] = { 0, 1, 7, 511, 512, 513, 4096, 16383, 16384, 16385, 65536 };
  int fd = open("/dev/zero", O_RDONLY);
  if(fd < 0) { return 1; }
  for(size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    for(unsigned j = 0; j < 10; j++) {
      memset(buffer, 0xa5, sizeof(buffer));
      if(read(fd, buffer + 1, sizes[i]) != (ssize_t)sizes[i]) { close(fd); return 2; }
      if(buffer[0] != 0xa5 || buffer[sizes[i] + 1] != 0xa5) { close(fd); return 3; }
      for(size_t n = 1; n <= sizes[i]; n++) {
        if(buffer[n] != 0) { close(fd); return 4; }
      }
    }
  }
  close(fd);
  fd = open("/dev/null", O_RDWR);
  if(fd < 0) { return 5; }
  int ok = read(fd, buffer, sizeof(buffer)) == 0 && write(fd, buffer, sizeof(buffer)) == sizeof(buffer);
  close(fd);
  return ok ? 0 : 6;
}

// Q35 fixture with an e1000 and an unsupported RTL8139 on separate slots.
static int check_hardware(const char* path) {
  FILE* file = fopen(path, "r");
  if(!file) { return 1; }
  char header[256], fields[512];
  unsigned intel = 0, realtek = 0, disk = 0, bridge = 0, keyboard = 0, linked = 0;
  while(fgets(header, sizeof(header), file) && fgets(fields, sizeof(fields), file)) {
    if(!strcmp(header, "PCI 0000:00:05.0  Intel 82540EM Ethernet controller\n") &&
       strstr(fields, "driver=e1000 id=8086:100e") && strstr(fields, "interface=eth0")) { intel++; }
    if(!strcmp(header, "PCI 0000:00:06.0  Unknown\n") &&
       strstr(fields, "driver=none id=10ec:8139 class=02/00/")) { realtek++; }
    if(!strcmp(header, "SATA sata0  SATA disk\n") && strstr(fields, "driver=ahci pci=")) { disk++; }
    if(!strncmp(header, "ACPI ", 5)) {
      if(strstr(fields, "driver=pciroot hid=PNP0A08")) { bridge++; }
      if(strstr(fields, "driver=ps2kb hid=PNP0303") && !strstr(fields, "uid=")) { keyboard++; }
      if(strstr(fields, "pci=0000:00:05.0") && strstr(fields, "driver=e1000")) { linked++; }
    }
  }
  fclose(file);
  if(intel == 1 && realtek == 1 && disk && bridge && keyboard && linked) { return 0; }
  fprintf(stderr, "lsh check: intel=%u realtek=%u disk=%u bridge=%u keyboard=%u linked=%u\n",
          intel, realtek, disk, bridge, keyboard, linked);
  return 1;
}

static int file_check(const char* path, const char* expected, int contains) {
  char buffer[8192];
  int fd = open(path, O_RDONLY);
  if(fd < 0) { return 1; }
  size_t used = 0;
  ssize_t n = 0;
  while(used < sizeof(buffer) - 1 && (n = read(fd, buffer + used, sizeof(buffer) - 1 - used)) > 0) {
    used += (size_t)n;
  }
  close(fd);
  if(n < 0) { return 1; }
  buffer[used] = '\0';
  if(contains) { return strstr(buffer, expected) ? 0 : 1; }
  size_t len = strlen(expected);
  return used == len + 1 && !memcmp(buffer, expected, len) && buffer[len] == '\n' ? 0 : 1;
}

static int run_suite(int negative) {
  char dir[128], env_dir[160];
  snprintf(dir, sizeof(dir), "/tmp/shell-validation-%d", (int)getpid());
  char state_path[256];
  snprintf(state_path, sizeof(state_path), "%s-state", dir);
  int reservation = open(state_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if(reservation < 0) { perror("shell_check: reserve workspace"); return 1; }
  close(reservation);
  setenv("SHELL_TEST_PREFIX", dir, 1);
  passed = failed = finished = 0;
  if(state_io(1)) { unlink(state_path); return 1; }
  snprintf(env_dir, sizeof(env_dir), "SHELL_TEST_PREFIX=%s", dir);
  char* env[] = { "PATH=/bin", "HOME=/", "PWD=/", env_dir,
                  negative ? "SHELL_TEST_NEGATIVE=1" : "SHELL_TEST_NEGATIVE=0", NULL };
  char* args[] = { "/bin/mosh", "/home/shell_validation.mosh", NULL };
  pid_t pid = fork();
  if(pid == 0) { execve(args[0], args, env); _exit(127); }
  int status = 0;
  int result = 1;
  if(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status)) {
    result = WEXITSTATUS(status);
  }
  if(state_io(0) != 0 || passed + failed == 0 || failed || !finished) { result = 1; }
  // tmpfs is flat: reserve a per-run prefix and remove only its known files.
  for(size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); i++) {
    char path[256];
    snprintf(path, sizeof(path), "%s-%s", dir, fixtures[i]);
    if(unlink(path) < 0 && errno != ENOENT) { result = 1; }
  }
  printf("SHELL_SUITE_EXIT=%d\n", result);
  return result;
}

static int stdio_check(void) {
  FILE* tmp=tmpfile();
  if(!tmp) { return 1; }
  char storage[64];
  if(setvbuf(tmp,storage,_IOLBF,sizeof(storage)) || fputs("abc\n",tmp) || ftell(tmp)!=4 ||
     dprintf(fileno(tmp),"def")!=3 || fseek(tmp,0,SEEK_SET)) { return 1; }
  char* line=NULL; size_t size=0;
  int ok=getline(&line,&size,tmp)==4 && !strcmp(line,"abc\n") &&
         getline(&line,&size,tmp)==3 && !strcmp(line,"def");
  free(line); fclose(tmp);
  FILE* child=popen("/bin/echo child","r");
  if(!child) { return 1; }
  ok=ok && fgets(storage,sizeof(storage),child) && !strcmp(storage,"child\n");
  int status=pclose(child);
  return !(ok && WIFEXITED(status) && WEXITSTATUS(status)==0);
}

int main(int argc, char** argv) {
  if(argc==2 && !strcmp(argv[1],"timezone")) {
    time_t before=1710053999,after=before+1;
    struct tm a,b;
    if(setenv("TZ","America/New_York",1) || !localtime_r(&before,&a) ||
       !localtime_r(&after,&b) || a.tm_hour!=1 || a.tm_min!=59 || a.tm_isdst ||
       b.tm_hour!=3 || !b.tm_isdst || mktime(&a)!=before || mktime(&b)!=after) { return 1; }
    before=1730611800; after=before+3600;
    if(!localtime_r(&before,&a) || !localtime_r(&after,&b) || a.tm_hour!=1 || b.tm_hour!=1 ||
       !a.tm_isdst || b.tm_isdst || mktime(&a)!=before || mktime(&b)!=after) { return 1; }
    if(setenv("TZ","EST5EDT,M3.2.0,M11.1.0",1) || !localtime_r(&before,&a) || !a.tm_isdst) { return 1; }
    return 0;
  }
  if(argc==2 && !strcmp(argv[1],"stdio")) { return stdio_check(); }
  if(argc==2 && !strcmp(argv[1],"root-mode")) {
    struct stat st;
    return stat("/root",&st) || !S_ISDIR(st.st_mode) || (st.st_mode&0777)!=0700 || st.st_uid!=0;
  }
  if(argc < 2 || !strcmp(argv[1], "run")) { return run_suite(argc > 2 && !strcmp(argv[2], "--negative")); }
  if(!strcmp(argv[1], "record") && argc == 4) {
    if(state_io(0)) { return 1; }
    char* end;
    long status = strtol(argv[3], &end, 10);
    int ok = end != argv[3] && *end == '\0' && status == 0;
    if(ok) { passed++; } else { failed++; }
    printf("%s %s\n", ok ? "PASS" : "FAIL", argv[2]);
    return state_io(1) == 0 ? 0 : 1;
  }
  if(!strcmp(argv[1], "summary")) {
    if(state_io(0)) { return 1; }
    finished = 1;
    if(state_io(1)) { return 1; }
    printf("SHELL_SUITE passed=%u failed=%u total=%u\n", passed, failed, passed + failed);
    return failed || !passed ? 1 : 0;
  }
  if(!strcmp(argv[1], "status") && argc == 4) { return strcmp(argv[2], argv[3]) != 0; }
  if(!strcmp(argv[1], "file") && argc == 4) { return file_check(argv[2], argv[3], 0); }
  if(!strcmp(argv[1], "contains") && argc == 4) { return file_check(argv[2], argv[3], 1); }
  if(!strcmp(argv[1], "listing") && argc == 4) {
    const char* name = strrchr(argv[3], '/');
    return file_check(argv[2], name ? name + 1 : argv[3], 1);
  }
  if(!strcmp(argv[1], "env") && argc == 4) {
    const char* value = getenv(argv[2]);
    return !value || strcmp(value, argv[3]);
  }
  if(!strcmp(argv[1], "absent") && argc == 3) { return getenv(argv[2]) != NULL; }
  if(!strcmp(argv[1], "kill-utility")) { return kill_utility(); }
  if(!strcmp(argv[1], "hardware") && argc == 3) { return check_hardware(argv[2]); }
  if(!strcmp(argv[1], "pointer-readers")) { return pointer_readers(); }
  if(!strcmp(argv[1], "devices")) { return devices(); }
  if(!strcmp(argv[1], "moe-signals")) { return moe_signals(); }
  if(!strcmp(argv[1], "exec-signals")) { return exec_signals(0); }
  if(!strcmp(argv[1], "exec-child")) { return exec_signals(1); }
  if(!strcmp(argv[1], "streams")) { puts("stdout-marker"); fputs("stderr-marker\n", stderr); return 0; }
  if(!strcmp(argv[1], "empty") && argc == 3) {
    struct stat st;
    return stat(argv[2], &st) || st.st_size != 0;
  }
  fprintf(stderr, "shell_check: unknown assertion\n");
  return 2;
}
