#include "internal.h"

ld_object_t objects[LD_OBJECTS];
unsigned object_count, order[LD_OBJECTS], order_count;
size_t ld_pagesize;
static const char* library_path;

static void diagnostic(const char* text) {
  __menios_syscall3(SYS_WRITE, 2, (long)text, strlen(text));
}

_Noreturn void ld_fail(const ld_object_t* o, const char* reason) {
  diagnostic("ld-menios: "); diagnostic(o->path); diagnostic(": "); diagnostic(reason); diagnostic("\n");
  for(unsigned i = object_count; i > 1; --i) {
    ld_object_t* child = &objects[i-1];
    if(child->span) { __menios_syscall2(SYS_MUNMAP, child->base, child->span); }
  }
  __menios_syscall1(SYS_EXIT, 127);
  __builtin_unreachable();
}

void* ld_range(const ld_object_t* o, uintptr_t va, size_t size, unsigned perms) {
  for(size_t i=0; i<o->phnum; ++i) {
    const Elf64_Phdr* p = &o->ph[i];
    if(p->p_type != PT_LOAD || (p->p_flags & perms) != perms || va < p->p_vaddr) { continue; }
    size_t offset = va - p->p_vaddr;
    if(offset < p->p_memsz && size <= p->p_memsz - offset) { return (void*)(o->bias + va); }
  }
  return NULL;
}

const char* ld_string(const ld_object_t* o, size_t offset) {
  size_t size = o->tags[DT_STRSZ];
  if(offset >= size) { return NULL; }
  const char* strings = ld_range(o, o->tags[DT_STRTAB], size, PF_R);
  if(!strings) { return NULL; }
  for(size_t i=offset; i<size; ++i) { if(!strings[i]) { return strings + offset; } }
  return NULL;
}

static void read_dynamic(ld_object_t* o) {
  bool found = false;
  for(size_t i = 0; i < o->phnum; ++i) {
    const Elf64_Phdr* p = &o->ph[i];
    if(p->p_type == PT_TLS && p->p_memsz) { ld_fail(o, "dynamic TLS unsupported"); }
    if(p->p_type != PT_DYNAMIC) { continue; }
    if(found || p->p_filesz % sizeof(ld_dyn_t)) { ld_fail(o, "invalid dynamic table"); }
    found = true;
    const ld_dyn_t* entries = ld_range(o, p->p_vaddr, p->p_filesz, PF_R);
    if(!entries || p->p_vaddr % 8) { ld_fail(o, "unmapped dynamic table"); }
    size_t n = p->p_filesz / sizeof(*entries), j = 0;
    for(; j<n && entries[j].tag != DT_NULL; ++j) {
      uint64_t tag = entries[j].tag, value = entries[j].value;
      if(tag == DT_NEEDED) {
        if(o->ndep == LD_DEPS || value > UINT32_MAX) { ld_fail(o, "invalid dependency"); }
        o->needed[o->ndep++] = value;
        continue;
      }
      if(tag == 0x6ffffffb) { // DT_FLAGS_1: NOW and PIE.
        if(value & ~(uint64_t)0x08000001) { ld_fail(o, "unsupported FLAGS_1"); }
        continue;
      }
      if(tag == 0x6ffffff9) { continue; } // DT_RELACOUNT is an optional acceleration hint.
      if(tag == 0x6ffffef5) { continue; } // GNU hash, unused by graph discovery.
      switch(tag) {
        case DT_INIT: case DT_INIT_ARRAY: case DT_INIT_ARRAYSZ:
        case DT_FINI: case DT_FINI_ARRAY: case DT_FINI_ARRAYSZ:
        case DT_PREINIT_ARRAY: case DT_PREINIT_ARRAYSZ:
        case DT_RELA: case DT_RELASZ: case DT_RELAENT: case DT_JMPREL:
        case DT_PLTREL: case DT_PLTRELSZ: case DT_PLTGOT:
        case DT_HASH: case DT_STRTAB: case DT_STRSZ: case DT_SYMTAB: case DT_SYMENT:
        case DT_SONAME: case DT_RUNPATH: case DT_DEBUG: case DT_BIND_NOW:
          break;
        case DT_FLAGS: if(value & ~8ull) { ld_fail(o, "unsupported FLAGS"); } break;
        default: ld_fail(o, "unsupported dynamic tag");
      }
      if(o->seen & (1ull<<tag)) { ld_fail(o, "duplicate dynamic tag"); }
      o->seen |= 1ull<<tag;
      o->tags[tag] = value;
    }
    if(j == n) { ld_fail(o, "unterminated dynamic table"); }
  }
  if(!found && o != objects) { ld_fail(o, "missing dynamic table"); }
  if(o->tags[DT_STRSZ] && !ld_range(o, o->tags[DT_STRTAB], o->tags[DT_STRSZ], PF_R)) {
    ld_fail(o, "invalid string table");
  }
  if((o->seen & (1ull<<DT_SONAME)) && !ld_string(o, o->tags[DT_SONAME])) { ld_fail(o, "invalid SONAME"); }
}

static bool valid_name(const char* name) {
  if(!name || !*name || !strcmp(name, ".") || !strcmp(name, "..")) { return false; }
  for(const char* p=name; *p; ++p) { if(*p=='/' || *p=='$') { return false; } }
  return true;
}

// Only normalized absolute search directories are supported in this ABI.
static bool directory_ok(const char* dir, size_t len) {
  if(!len || dir[0] != '/' || (len > 1 && dir[len-1] == '/')) { return false; }
  size_t start = 1;
  for(size_t i=1; i<=len; ++i) {
    if(i<len && dir[i]=='$') { return false; }
    if(i<len && dir[i]!='/') { continue; }
    size_t n = i-start;
    if((!n && len>1) || (n==1 && dir[start]=='.') || (n==2 && dir[start]=='.' && dir[start+1]=='.')) {
      return false;
    }
    start = i+1;
  }
  return true;
}

static int open_dependency(ld_object_t* from, const char* name, char* path) {
  const char* runpath = NULL;
  if(from->seen & (1ull<<DT_RUNPATH)) {
    runpath = ld_string(from, from->tags[DT_RUNPATH]);
    if(!runpath) { ld_fail(from, "invalid RUNPATH"); }
  }
  const char* lists[] = {library_path, runpath, "/lib:/usr/lib"};
  size_t n = strlen(name);
  for(size_t i=0; i<3; ++i) {
    const char* dir = lists[i];
    while(dir && *dir) {
      size_t len = 0;
      while(dir[len] && dir[len]!=':') { ++len; }
      if(!directory_ok(dir,len) || len+n+2 > LD_PATH) { ld_fail(from, "invalid search directory"); }
      memcpy(path, dir, len);
      size_t at = len;
      if(path[at-1]!='/') { path[at++]='/'; }
      memcpy(path+at, name, n+1);
      long fd = __menios_syscall3(SYS_OPEN, (long)path, 0, 0);
      if(fd >= 0) { return fd; }
      if(fd != -ENOENT && fd != -ENOTDIR) { ld_fail(from, path); }
      dir = dir[len] ? dir+len+1 : NULL;
    }
  }
  ld_fail(from, name);
}

static unsigned load_dependency(ld_object_t* from, const char* name) {
  if(!valid_name(name)) { ld_fail(from, "invalid NEEDED name"); }
  char path[LD_PATH];
  int fd = open_dependency(from, name, path);
  struct stat st;
  if(__menios_syscall2(SYS_FSTAT, fd, (long)&st) < 0 || !S_ISREG(st.st_mode) ||
     st.st_size <= 0 || st.st_size > MENIOS_IMAGE_MAX_FILE) { ld_fail(from, path); }
  for(unsigned i=1; i<object_count; ++i) {
    if(!strcmp(path, objects[i].path) || (st.st_dev && st.st_ino && st.st_dev == objects[i].dev &&
                                         st.st_ino == objects[i].ino)) {
      __menios_syscall1(SYS_CLOSE, fd);
      return i;
    }
  }
  if(object_count == LD_OBJECTS) { ld_fail(from, "object limit"); }
  unsigned index = object_count++;
  ld_object_t* o = &objects[index];
  memcpy(o->path, path, strlen(path)+1);
  o->dev = st.st_dev; o->ino = st.st_ino;
  long file = __menios_syscall6(SYS_MMAP, 0, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
  if(file < 0) { ld_fail(o, "cannot read headers"); }
  const Elf64_Ehdr* h = (const void*)file;
  elf_plan_t plan;
  if(!elf_dynamic_plan(h, st.st_size, ld_pagesize, false, &plan) || h->e_type != ET_DYN ||
     plan.interp || h->e_phnum > LD_PHDRS) { ld_fail(o, "invalid shared ELF"); }
  o->phnum = h->e_phnum;
  memcpy(o->ph, (const char*)h + h->e_phoff, o->phnum*sizeof(*o->ph));
  long base = __menios_syscall6(SYS_MAP_IMAGE, fd, 0, plan.span, plan.alignment, (long)plan.segments, plan.count);
  __menios_syscall2(SYS_MUNMAP, file, st.st_size);
  __menios_syscall1(SYS_CLOSE, fd);
  if(base < 0) { ld_fail(o, "cannot map image"); }
  o->base = base; o->span = plan.span; o->bias = base-plan.origin;
  if(memcmp(o->ph, (void*)(o->bias + plan.phdr), o->phnum*sizeof(*o->ph))) { ld_fail(o, "headers changed"); }
  read_dynamic(o);
  if(o->seen & (1ull<<DT_SONAME)) {
    const char* soname = ld_string(o, o->tags[DT_SONAME]);
    for(unsigned i=1; i<index; ++i) {
      ld_object_t* other = &objects[i];
      if((other->seen & (1ull<<DT_SONAME)) && !strcmp(ld_string(other, other->tags[DT_SONAME]), soname)) {
        ld_fail(o, "conflicting SONAME");
      }
    }
  }
  return index;
}

static void visit(unsigned index) {
  ld_object_t* o = &objects[index];
  if(o->visit == 2) { return; }
  if(o->visit == 1) { ld_fail(o, "dependency cycle"); }
  o->visit = 1;
  for(size_t i=0; i<o->ndep; ++i) { visit(o->deps[i]); }
  o->visit = 2;
  order[order_count++] = index;
}

uintptr_t ld_start(const uintptr_t* sp) {
  const char* const* env = (const void*)(sp + sp[0] + 2);
  const uintptr_t* aux = (const void*)env;
  while(*aux) { ++aux; }
  uintptr_t entry = 0;
  const Elf64_Phdr* ph = NULL;
  bool secure = true;
  ld_object_t* main = objects;
  memcpy(main->path, "<main>", 7);
  object_count = 1;
  for(++aux; aux[0]; aux+=2) {
    switch(aux[0]) {
      case AT_ENTRY: entry = aux[1]; break;
      case AT_PHNUM: main->phnum = aux[1]; break;
      case AT_PHDR: ph = (const void*)aux[1]; break;
      case AT_PAGESZ: ld_pagesize = aux[1]; break;
      case AT_MENIOS_BIAS: main->bias = aux[1]; break;
      case AT_SECURE: secure = aux[1] != 0; break;
    }
  }
  if(!entry || !ph || !main->phnum || main->phnum > LD_PHDRS || ld_pagesize != 4096) { ld_fail(main, "invalid auxv"); }
  if(!secure) {
    for(; *env; ++env) {
      if(strlen(*env) >= 16 && !memcmp(*env,"LD_LIBRARY_PATH=",16)) { library_path = *env+16; break; }
    }
  }
  memcpy(main->ph, ph, main->phnum*sizeof(*ph));
  read_dynamic(main);
  // Breadth-first discovery preserves NEEDED order for global symbol scope.
  for(unsigned i=0; i<object_count; ++i) {
    ld_object_t* o = &objects[i];
    for(size_t j=0; j<o->ndep; ++j) { o->deps[j] = load_dependency(o, ld_string(o, o->needed[j])); }
  }
  visit(0);
  ld_relocate();
  ld_prepare_hooks();
  return entry;
}
