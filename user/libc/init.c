#include <unistd.h>

int __menios_pthread_init(void);
void __menios_env_init(int argc, char** argv, char** envp);
void __menios_env_fini(void);
void __menios_atexit_run(void);
void __menios_flush_open_streams(void);

typedef void (*elf_hook)(void);
extern elf_hook const __preinit_array_start[], __preinit_array_end[];
extern elf_hook const __init_array_start[], __init_array_end[];
extern elf_hook const __fini_array_start[], __fini_array_end[];

static elf_hook dynamic_finalize;

// The interpreter has finished relocation and RELRO. The initial thread's
// runtime and environment must be usable before the first application hook.
void __menios_init_dynamic_libc(int argc, char** argv, char** envp, elf_hook initialize, elf_hook finalize) {
  if(!__menios_pthread_init()) { _exit(127); }
  __menios_env_init(argc, argv, envp);
  dynamic_finalize = finalize;
  initialize();
}

void __menios_init_libc(int argc, char** argv, char** envp) {
  __menios_pthread_init();
  __menios_env_init(argc, argv, envp);
  for(elf_hook const* p = __preinit_array_start; p != __preinit_array_end; ++p) { (*p)(); }
  for(elf_hook const* p = __init_array_start; p != __init_array_end; ++p) { (*p)(); }
}

void __menios_fini_libc(void) {
  __menios_atexit_run();
  if(dynamic_finalize) { dynamic_finalize(); }
  else {
    for(elf_hook const* p = __fini_array_end; p != __fini_array_start;) { (*--p)(); }
  }
  __menios_flush_open_streams();
  __menios_env_fini();
}
