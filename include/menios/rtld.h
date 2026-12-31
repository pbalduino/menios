#ifndef MENIOS_RTLD_H
#define MENIOS_RTLD_H
#include <stddef.h>
#include <stdint.h>

// Between the target interpreter, crt0-dynamic and the process libc.
#define MENIOS_TLS_MODULES 32
struct menios_tls_module {
  const void* image;
  size_t initialized, size, alignment, residue;
  size_t tp_distance; // Zero for a module admitted after startup.
};
struct menios_tls_index;
#define MENIOS_DL_ERROR 256
struct menios_rtld {
  void* (*open)(const char*, int, char*);
  void* (*symbol)(void*, const char*, char*, void* (*tls)(const struct menios_tls_index*));
  int (*close)(void*, char*);
  long (*fork_process)(void);
  size_t prefix, alignment;
  unsigned generation; // Number of published slots. IDs are one-based.
  struct menios_tls_module modules[MENIOS_TLS_MODULES];
};
struct menios_tls_index { size_t module, offset; };
#endif
