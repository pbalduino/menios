#ifndef MENIOS_RTLD_INTERNAL_H
#define MENIOS_RTLD_INTERNAL_H

#include <menios/elf_plan.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <sys/stat.h>
#include <errno.h>
#include <menios/rtld.h>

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
  unsigned visit, tls_id, references;
  uintptr_t handle;
  uint32_t suppliers, local_scope;
  bool lazy, bind_now;
  uintptr_t* resolved_plt;
  size_t plt_count;
  bool global, pinned, unloading;
  struct menios_tls_module tls;
  const uint32_t* hash;
  const ld_symbol_t* symbols;
  size_t symbol_count;
} ld_object_t;
#pragma GCC visibility push(hidden)
extern ld_object_t objects[LD_OBJECTS];
extern unsigned object_count, order[LD_OBJECTS], order_count;
extern size_t ld_pagesize;
extern struct menios_rtld ld_runtime;
void ld_tls_plan(ld_object_t*, bool startup, size_t* prefix, size_t* alignment, unsigned* generation);
void ld_tls_publish(uint32_t mask, unsigned generation);
#define LD_BIT(i) (UINT32_C(1) << (i))
extern unsigned discovery[LD_OBJECTS], discovery_count;
extern uint32_t ld_staged;
void ld_relocate_set(uint32_t mask);
void ld_relocate(void);
const ld_symbol_t* ld_find_symbol(ld_object_t*, const char*);
uintptr_t ld_symbol_value(ld_object_t*, const ld_symbol_t*);
void ld_collect_hooks(uint32_t mask);
void ld_init_one(unsigned index);
bool ld_initialized(unsigned index);
void ld_fini_one(unsigned index);
void ld_loader_api(void);
extern bool ld_force_eager;
uintptr_t ld_plt_bind(ld_object_t*,size_t);
void ld_plt_entry(void);
uintptr_t ld_resolve_slot(ld_object_t*,size_t,bool store);
void ld_force_now(uint32_t scope);

void ld_recover(const ld_object_t*, const char*);
unsigned ld_load(ld_object_t*, const char*, bool absolute);
void ld_visit(unsigned);
void ld_drop_io(void);
void ld_lifecycle_enter(void);
void ld_lifecycle_leave(void);

void ld_prepare_hooks(void);
void ld_initialize(void);
void ld_finalize(void);
bool ld_finishing(void);
void* ld_range(const ld_object_t* o, uintptr_t va, size_t size, unsigned permissions);
const char* ld_string(const ld_object_t* o, size_t offset);
_Noreturn void ld_fail(const ld_object_t* o, const char* reason);
#pragma GCC visibility pop
#endif
