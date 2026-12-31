#include <unistd.h>
#include <menios/rtld.h>
int __menios_pthread_dynamic_init(const struct menios_rtld* runtime);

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
const struct menios_rtld* __menios_rtld;

// The interpreter has finished relocation and RELRO. The initial thread's
// runtime and environment must be usable before the first application hook.
void __menios_init_dynamic_libc(int argc, char** argv, char** envp, elf_hook initialize, elf_hook finalize,
                                const struct menios_rtld* runtime) {
  __menios_rtld = runtime;
  if(!__menios_pthread_dynamic_init(runtime)) { _exit(127); }
  __menios_env_init(argc, argv, envp);
  dynamic_finalize = finalize;
  initialize();
}

#ifndef MENIOS_SHARED_LIBC
void __menios_init_libc(int argc, char** argv, char** envp) {
  __menios_pthread_init();
  __menios_env_init(argc, argv, envp);
  for(elf_hook const* p = __preinit_array_start; p != __preinit_array_end; ++p) { (*p)(); }
  for(elf_hook const* p = __init_array_start; p != __init_array_end; ++p) { (*p)(); }
}

#endif

void __menios_fini_libc(void) {
  __menios_atexit_run();
  if(dynamic_finalize) { dynamic_finalize(); }
#ifndef MENIOS_SHARED_LIBC
  else {
    for(elf_hook const* p = __fini_array_end; p != __fini_array_start;) { (*--p)(); }
  }
#endif
  __menios_flush_open_streams();
  __menios_env_fini();
}
