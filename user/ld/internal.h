#ifndef MENIOS_RTLD_INTERNAL_H
#define MENIOS_RTLD_INTERNAL_H

#include <menios/elf_plan.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <sys/stat.h>
#include <errno.h>

enum { LD_OBJECTS=32, LD_PHDRS=MENIOS_ELF_MAX_PHDRS, LD_DEPS=32, LD_PATH=256 };
enum {
  DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_PLTGOT, DT_HASH, DT_STRTAB, DT_SYMTAB,
  DT_RELA, DT_RELASZ, DT_RELAENT, DT_STRSZ, DT_SYMENT, DT_INIT, DT_FINI,
  DT_SONAME, DT_RPATH, DT_SYMBOLIC, DT_REL, DT_RELSZ, DT_RELENT, DT_PLTREL,
  DT_DEBUG, DT_TEXTREL, DT_JMPREL, DT_BIND_NOW, DT_INIT_ARRAY, DT_FINI_ARRAY,
  DT_INIT_ARRAYSZ, DT_FINI_ARRAYSZ, DT_RUNPATH, DT_FLAGS, DT_PREINIT_ARRAY=32,
  DT_PREINIT_ARRAYSZ, LD_TAG_COUNT
};
typedef struct {
  uint32_t name;
  uint8_t info, other;
  uint16_t section;
  uint64_t value, size;
} ld_symbol_t;
typedef struct { uint64_t offset, info; int64_t addend; } ld_rela_t;
typedef struct { int64_t tag; uint64_t value; } ld_dyn_t;
typedef struct {
  char path[LD_PATH];
  uintptr_t bias, base;
  size_t span, phnum;
  Elf64_Phdr ph[LD_PHDRS];
  uint64_t tags[LD_TAG_COUNT];
  uint64_t seen;
  uint32_t needed[LD_DEPS];
  unsigned deps[LD_DEPS];
  size_t ndep;
  dev_t dev;
  ino_t ino;
  unsigned visit;
  const uint32_t* hash;
  const ld_symbol_t* symbols;
  size_t symbol_count;
} ld_object_t;
extern ld_object_t objects[LD_OBJECTS];
extern unsigned object_count, order[LD_OBJECTS], order_count;
extern size_t ld_pagesize;
void ld_relocate(void);
void ld_prepare_hooks(void);
void ld_initialize(void);
void ld_finalize(void);
void* ld_range(const ld_object_t* o, uintptr_t va, size_t size, unsigned permissions);
const char* ld_string(const ld_object_t* o, size_t offset);
_Noreturn void ld_fail(const ld_object_t* o, const char* reason);
#endif
