#include <menios/syscall.h>
#include <menios/syscall_user.h>
extern int check_imports(void);
int override = 7;
static int value;
static int* const sealed __attribute__((used,section(".data.rel.ro"))) = &value;
void _start(void) {
  long fd = __menios_syscall3(SYS_OPEN, (long)"/dev/zero", 0, 0);
  long rc = fd < 0 ? 0 : __menios_syscall3(SYS_READ, fd, (long)&sealed, sizeof(sealed));
  __menios_syscall1(SYS_CLOSE, fd);
  __menios_syscall1(SYS_EXIT, check_imports() && rc == -14 ? 0 : 66);
}
