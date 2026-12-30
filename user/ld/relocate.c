#include "internal.h"

static const void* readonly_table(ld_object_t* o, uintptr_t va, size_t bytes, size_t alignment) {
  const void* ptr = ld_range(o, va, bytes, PF_R);
  if(!ptr || va % alignment || ld_range(o, va, 1, PF_W)) { ld_fail(o, "invalid relocation metadata range"); }
  return ptr;
}

static void prepare_symbols(ld_object_t* o) {
  if(!o->tags[DT_SYMTAB] && !o->tags[DT_HASH]) { return; }
  if(!o->tags[DT_HASH] || !o->tags[DT_SYMTAB] || o->tags[DT_SYMENT] != sizeof(ld_symbol_t)) {
    ld_fail(o, "expected SysV hash and ELF64 symbol table");
  }
  const uint32_t* hash = readonly_table(o, o->tags[DT_HASH], 8, 4);
  size_t buckets=hash[0], count=hash[1];
  if(!buckets || !count) { ld_fail(o, "empty symbol hash"); }
  o->hash = readonly_table(o, o->tags[DT_HASH], (2+buckets+count)*4, 4);
  o->symbols = readonly_table(o, o->tags[DT_SYMTAB], count*sizeof(ld_symbol_t), 8);
  readonly_table(o, o->tags[DT_STRTAB], o->tags[DT_STRSZ], 1);
  o->symbol_count = count;
  for(size_t i=2; i<2+buckets+count; ++i) {
    if(hash[i] >= count) { ld_fail(o, "invalid symbol hash index"); }
  }
}

static uint32_t elf_hash(const char* name) {
  uint32_t h=0;
  while(*name) {
    h = (h<<4) + (unsigned char)*name++;
    uint32_t high = h & 0xf0000000;
    h = (h ^ (high>>24)) & ~high;
  }
  return h;
}

static uintptr_t symbol_value(ld_object_t* o, const ld_symbol_t* sym) {
  unsigned type = sym->info & 15;
  if(type > 2 || (sym->info>>4) > 2 || !sym->section) { ld_fail(o, "unsupported symbol"); }
  if(sym->section == 0xfff1) { return sym->value; } // SHN_ABS
  if(sym->section >= 0xff00 || !ld_range(o, sym->value, sym->size ? sym->size : 1,
                                        type == 2 ? PF_X : PF_R)) { ld_fail(o, "invalid symbol definition"); }
  return o->bias + sym->value;
}

static uintptr_t resolve(ld_object_t* from, size_t index) {
  if(index >= from->symbol_count) { ld_fail(from, "invalid symbol index"); }
  const ld_symbol_t* ref = &from->symbols[index];
  unsigned bind = ref->info>>4, vis = ref->other & 3;
  if(bind > 2 || (ref->info & 15) > 2 || (ref->other & ~3)) { ld_fail(from, "unsupported symbol type"); }
  if(bind == 0 || vis != 0) { return symbol_value(from, ref); }
  const char* name = ld_string(from, ref->name);
  if(!name || !*name) { ld_fail(from, "invalid symbol name"); }
  uint32_t h = elf_hash(name);
  for(size_t i=0; i<object_count; ++i) {
    ld_object_t* o = &objects[i];
    if(!o->hash) { continue; }
    const uint32_t* buckets = o->hash+2;
    const uint32_t* chain = buckets+o->hash[0];
    size_t steps=0;
    for(uint32_t j=buckets[h%o->hash[0]]; j; j=chain[j]) {
      if(++steps > o->symbol_count) { ld_fail(o, "cyclic symbol hash"); }
      const ld_symbol_t* sym = o->symbols+j;
      if(!sym->section || !(sym->info>>4) || (sym->other & 3)==1 || (sym->other & 3)==2) { continue; }
      const char* candidate = ld_string(o, sym->name);
      if(!candidate) { ld_fail(o, "invalid symbol string"); }
      if(!strcmp(name, candidate)) { return symbol_value(o, sym); }
    }
  }
  if(bind == 2) { return 0; }
  ld_fail(from, name);
}

static void apply_table(ld_object_t* o, uintptr_t va, size_t bytes) {
  if(!bytes) { return; }
  if(!va || bytes % sizeof(ld_rela_t)) { ld_fail(o, "invalid RELA size"); }
  const ld_rela_t* table = readonly_table(o, va, bytes, 8);
  for(size_t i=0; i<bytes/sizeof(*table); ++i) {
    const ld_rela_t* r = &table[i];
    unsigned type = (uint32_t)r->info;
    size_t index = r->info>>32;
    if(!type) { continue; } // R_X86_64_NONE
    uintptr_t* dest = ld_range(o, r->offset, sizeof(*dest), PF_W);
    if(!dest || r->offset % 8) { ld_fail(o, "invalid relocation target"); }
    switch(type) {
      case 8: // RELATIVE: B + A
        if(index) { ld_fail(o, "symbol on relative relocation"); }
        *dest = o->bias + r->addend;
        break;
      case 1: *dest = resolve(o, index) + r->addend; break; // R_X86_64_64: S + A
      case 6: case 7: *dest = resolve(o, index); break; // GLOB_DAT and JUMP_SLOT: S
      default: ld_fail(o, "unsupported AMD64 relocation");
    }
  }
}

static void seal_relro(ld_object_t* o) {
  for(size_t i=0; i<o->phnum; ++i) {
    const Elf64_Phdr* p = o->ph+i;
    if(p->p_type != PT_GNU_RELRO || !p->p_memsz) { continue; }
    uintptr_t first = (o->bias+p->p_vaddr) & ~(ld_pagesize-1);
    if(p->p_vaddr > UINTPTR_MAX-p->p_memsz) { ld_fail(o, "invalid RELRO"); }
    uintptr_t end = (o->bias+p->p_vaddr+p->p_memsz) & ~(ld_pagesize-1);
    if(end == first) { continue; }
    if(!ld_range(o, p->p_vaddr, end-(o->bias+p->p_vaddr), PF_W) ||
       __menios_syscall3(SYS_MPROTECT, first, end-first, PROT_READ)) { ld_fail(o, "cannot seal RELRO"); }
  }
}

void ld_relocate(void) {
  for(size_t i=0; i<object_count; ++i) { prepare_symbols(objects+i); }
  for(size_t i=0; i<order_count; ++i) {
    ld_object_t* o = &objects[order[i]];
    if((o->tags[DT_RELASZ] && o->tags[DT_RELAENT] != sizeof(ld_rela_t)) ||
       (o->tags[DT_PLTRELSZ] && o->tags[DT_PLTREL] != DT_RELA)) { ld_fail(o, "invalid RELA format"); }
    apply_table(o, o->tags[DT_RELA], o->tags[DT_RELASZ]);
    apply_table(o, o->tags[DT_JMPREL], o->tags[DT_PLTRELSZ]);
    seal_relro(o);
  }
}
