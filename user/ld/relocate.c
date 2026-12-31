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

uintptr_t ld_symbol_value(ld_object_t* o, const ld_symbol_t* sym) {
  unsigned type = sym->info & 15;
  if(type > 2 || (sym->info>>4) > 2 || !sym->section) { ld_fail(o, "unsupported symbol"); }
  if(sym->section == 0xfff1) { return sym->value; } // SHN_ABS
  if(sym->section >= 0xff00 || !ld_range(o, sym->value, sym->size ? sym->size : 1,
                                        type == 2 ? PF_X : PF_R)) { ld_fail(o, "invalid symbol definition"); }
  return o->bias + sym->value;
}

const ld_symbol_t* ld_find_symbol(ld_object_t* o, const char* name) {
  if(!o->hash) { return NULL; }
  uint32_t h = elf_hash(name);
  const uint32_t* buckets = o->hash+2;
  const uint32_t* chain = buckets+o->hash[0];
  size_t steps=0;
  for(uint32_t j=buckets[h%o->hash[0]]; j; j=chain[j]) {
    if(++steps > o->symbol_count) { ld_fail(o, "cyclic symbol hash"); }
    const ld_symbol_t* sym = o->symbols+j;
    if(!sym->section || !(sym->info>>4) || (sym->other & 3)==1 || (sym->other & 3)==2) { continue; }
    const char* candidate = ld_string(o, sym->name);
    if(!candidate) { ld_fail(o, "invalid symbol string"); }
    if(!strcmp(name, candidate)) { return sym; }
  }
  return NULL;
}

static const ld_symbol_t* definition(ld_object_t* from, size_t index, ld_object_t** owner, bool retain) {
  if(index >= from->symbol_count) { ld_fail(from, "invalid symbol index"); }
  const ld_symbol_t* ref = &from->symbols[index];
  unsigned bind = ref->info>>4, vis = ref->other & 3;
  if(bind > 2 || ((ref->info & 15) > 2 && (ref->info & 15) != 6) || (ref->other & ~3)) { ld_fail(from, "unsupported symbol type"); }
  if(bind == 0 || vis != 0) { *owner = from; return ref; }
  const char* name = ld_string(from, ref->name);
  if(!name || !*name) { ld_fail(from, "invalid symbol name"); }
  for(unsigned i=0; i<discovery_count; ++i) {
    unsigned j = discovery[i];
    ld_object_t* o = objects+j;
    if((o->unloading && !from->unloading) || (!o->global && !(from->local_scope & LD_BIT(j)))) { continue; }
    const ld_symbol_t* sym = ld_find_symbol(o,name);
    if(sym) {
      *owner=o;
      if(retain) { from->suppliers |= LD_BIT(j); }
      return sym;
    }
  }
  if(bind == 2) { return 0; }
  ld_fail(from, name);
}

static uintptr_t resolve(ld_object_t* from, size_t index) {
  ld_object_t* owner;
  const ld_symbol_t* symbol = definition(from, index, &owner,true);
  return symbol ? ld_symbol_value(owner, symbol) : 0;
}

static uintptr_t tls_relocation(ld_object_t* o, unsigned type, size_t index, int64_t addend) {
  ld_object_t* owner = o;
  uint64_t offset = 0;
  if(index) {
    const ld_symbol_t* sym = definition(o, index, &owner,true);
    if(!sym || (sym->info & 15) != 6 || !sym->section || sym->section >= 0xff00 ||
       sym->value >= owner->tls.size || sym->size > owner->tls.size-sym->value) {
      ld_fail(o, "invalid TLS symbol");
    }
    offset = sym->value;
  }
  if(!owner->tls_id) { ld_fail(o, "missing TLS module"); }
  if(type == 16) {
    if(addend) { ld_fail(o, "unexpected module ID addend"); }
    return owner->tls_id;
  }
  if((addend < 0 && offset < 0ull-(uint64_t)addend) || offset+addend >= owner->tls.size) {
    ld_fail(o, "TLS offset out of range");
  }
  if(type == 17) { return offset + addend; }
  if(!owner->tls.tp_distance) { ld_fail(o, "initial-exec TLS requires startup allocation"); }
  return offset + addend - owner->tls.tp_distance;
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
      case 16: case 17: case 18:
        *dest = tls_relocation(o, type, index, r->addend);
        break;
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

// The opt-in GNU x86-64 PLT profile uses one ordered GOT slot per
// JUMP_SLOT. Only that slot can be patched by the resolver.
static const ld_rela_t* plt_slot(ld_object_t* o, size_t i) {
  size_t size=o->tags[DT_PLTRELSZ];
  if(size%sizeof(ld_rela_t) || i>=size/sizeof(ld_rela_t)) { ld_fail(o,"invalid PLT index"); }
  const ld_rela_t* entries=readonly_table(o,o->tags[DT_JMPREL],size,8);
  const ld_rela_t* r=entries+i;
  if((uint32_t)r->info!=7 || r->addend || !(r->info>>32) || (r->info>>32)>=o->symbol_count ||
     r->offset != o->tags[DT_PLTGOT]+(3+i)*8 || !ld_range(o,r->offset,8,PF_W)) {
    ld_fail(o,"invalid lazy PLT slot");
  }
  return r;
}

uintptr_t ld_resolve_slot(ld_object_t* o, size_t i, bool store) {
  const ld_rela_t* r=plt_slot(o,i);
  if(o->resolved_plt[i]) { return o->resolved_plt[i]; }
  ld_object_t* owner=NULL;
  const ld_symbol_t* sym=definition(o,r->info>>32,&owner,store);
  if(!sym || (sym->info & 15)!=2) { ld_fail(o,"expected PLT function"); }
  uintptr_t address=ld_symbol_value(owner,sym);
  if(store) {
    o->resolved_plt[i]=address;
    __atomic_store_n((uintptr_t*)(o->bias+r->offset),address,__ATOMIC_RELEASE);
  }
  return address;
}

void ld_force_now(uint32_t mask) {
  // Complete validation before changing any slot in a previously loaded DSO.
  for(unsigned pass=0;pass<2;++pass) {
    for(unsigned j=0;j<object_count;++j) {
      ld_object_t* o=objects+j;
      if(!(mask & LD_BIT(j)) || !o->lazy) { continue; }
      for(size_t i=0;i<o->tags[DT_PLTRELSZ]/sizeof(ld_rela_t);++i) { ld_resolve_slot(o,i,pass!=0); }
    }
  }
}

static void prepare_plt(ld_object_t* o) {
  size_t bytes=o->tags[DT_PLTRELSZ];
  o->lazy = o->lazy && bytes && !o->bind_now && !(o->tags[DT_FLAGS] & 8) && !(o->seen & (1ull<<DT_BIND_NOW));
  if(!o->lazy) { apply_table(o,o->tags[DT_JMPREL],bytes); return; }
  uintptr_t gotva=o->tags[DT_PLTGOT];
  uintptr_t* got=ld_range(o,gotva,24,PF_W);
  if(!got || (gotva%8) || bytes%sizeof(ld_rela_t)) { ld_fail(o,"invalid lazy GOT"); }
  o->plt_count = bytes/sizeof(ld_rela_t);
  readonly_table(o,o->tags[DT_JMPREL],bytes,8);
  long memory=__menios_syscall6(SYS_MMAP,0,o->plt_count*sizeof(uintptr_t),PROT_READ|PROT_WRITE,
                                MAP_ANON|MAP_PRIVATE,-1,0);
  if(memory<0) { ld_fail(o,"cannot allocate lazy binding table"); }
  o->resolved_plt=(void*)memory;
  for(size_t i=0;i<o->plt_count;++i) {
    const ld_rela_t* r=plt_slot(o,i);
    uintptr_t* slot=(void*)(o->bias+r->offset);
    if(!ld_range(o,*slot,1,PF_X)) { ld_fail(o,"invalid PLT entry"); }
    for(size_t k=0;k<o->phnum;++k) {
      const Elf64_Phdr* p=o->ph+k;
      if(p->p_type==PT_GNU_RELRO && r->offset/ld_pagesize >= p->p_vaddr/ld_pagesize &&
         r->offset/ld_pagesize < (p->p_vaddr+p->p_memsz)/ld_pagesize) { ld_fail(o,"lazy slot in RELRO"); }
    }
    *slot += o->bias;
  }
  got[1]=(uintptr_t)o;
  got[2]=(uintptr_t)ld_plt_entry;
}

static void seal_relro(ld_object_t* o) {
  for(size_t i=0; i<o->phnum; ++i) {
    const Elf64_Phdr* p = o->ph+i;
    if(p->p_type != PT_GNU_RELRO || !p->p_memsz) { continue; }
    uintptr_t first = (o->bias+p->p_vaddr) & ~(ld_pagesize-1);
    if(p->p_vaddr > UINTPTR_MAX-p->p_memsz) { ld_fail(o, "invalid RELRO"); }
    uintptr_t end = (o->bias+p->p_vaddr+p->p_memsz) & ~(ld_pagesize-1);
    if(end == first) { continue; }
    // GNU ld may extend RELRO into the zero padding at the end of the
    // writable LOAD's last mapped page. Validate ownership at page granularity.
    bool covered = false;
    for(size_t j=0; j<o->phnum; ++j) {
      const Elf64_Phdr* load = o->ph+j;
      if(load->p_type != PT_LOAD || !(load->p_flags & PF_W) || !load->p_memsz) { continue; }
      uintptr_t start = o->bias + load->p_vaddr;
      uintptr_t last = start + load->p_memsz-1;
      if(o->bias+p->p_vaddr >= start && o->bias+p->p_vaddr <= last &&
         (end-1)/ld_pagesize <= last/ld_pagesize) { covered = true; break; }
    }
    if(!covered ||
       __menios_syscall3(SYS_MPROTECT, first, end-first, PROT_READ)) { ld_fail(o, "cannot seal RELRO"); }
  }
}

void ld_relocate_set(uint32_t mask) {
  for(size_t i=0; i<object_count; ++i) { if(mask & LD_BIT(i)) { prepare_symbols(objects+i); } }
  for(size_t i=0; i<order_count; ++i) {
    if(!(mask & LD_BIT(order[i]))) { continue; }
    ld_object_t* o = &objects[order[i]];
    if((o->tags[DT_RELASZ] && o->tags[DT_RELAENT] != sizeof(ld_rela_t)) ||
       (o->tags[DT_PLTRELSZ] && o->tags[DT_PLTREL] != DT_RELA)) { ld_fail(o, "invalid RELA format"); }
    apply_table(o, o->tags[DT_RELA], o->tags[DT_RELASZ]);
    prepare_plt(o);
    seal_relro(o);
  }
}

void ld_relocate(void) { ld_relocate_set(UINT32_MAX); }
