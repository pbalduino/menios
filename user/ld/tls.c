#include "internal.h"

struct menios_rtld ld_runtime;

// Prepare privately during the load transaction; publish only after relocation.
// TLS modules stay mapped until exec/exit, so published slots are immutable.
void ld_tls_plan(ld_object_t* o, bool startup, size_t* prefix, size_t* alignment, unsigned* generation) {
  for(size_t i=0; i<o->phnum; ++i) {
    const Elf64_Phdr* p = o->ph+i;
    if(p->p_type != PT_TLS) { continue; }
    size_t a = p->p_align ? p->p_align : 1;
    if(o->tls_id || a > 4096 || (a & (a-1)) || p->p_filesz > p->p_memsz ||
       p->p_vaddr > UINTPTR_MAX-p->p_memsz || p->p_offset > UINTPTR_MAX-p->p_filesz ||
       p->p_memsz > MENIOS_IMAGE_MAX_FILE || ((p->p_offset ^ p->p_vaddr) & (a-1)) ||
       *generation >= MENIOS_TLS_MODULES) { ld_fail(o, "invalid TLS segment"); }
    const void* image = NULL;
    if(p->p_filesz) {
      for(size_t j=0; j<o->phnum; ++j) {
        const Elf64_Phdr* load = o->ph+j;
        if(load->p_type != PT_LOAD || !(load->p_flags & PF_R) || p->p_offset < load->p_offset) { continue; }
        size_t skip = p->p_offset-load->p_offset;
        if(skip <= load->p_filesz && p->p_filesz <= load->p_filesz-skip &&
           p->p_vaddr == load->p_vaddr+skip) { image = (const void*)(o->bias+p->p_vaddr); break; }
      }
      if(!image) { ld_fail(o, "unmapped TLS template"); }
    }
    size_t size = p->p_memsz ? p->p_memsz : 1;
    size_t residue = p->p_vaddr & (a-1);
    struct menios_tls_module module = {image,p->p_filesz,size,a,residue,0};
    if(startup) {
      size_t distance = ((*prefix+size+residue+a-1) & ~(a-1))-residue;
      if(distance > MENIOS_IMAGE_MAX_FILE) { ld_fail(o, "static TLS limit"); }
      module.tp_distance = distance;
      *prefix = distance;
      if(a > *alignment) { *alignment = a; }
    }
    o->tls = module;
    o->tls_id = ++*generation;
  }
}

void ld_tls_publish(uint32_t mask, unsigned generation) {
  for(unsigned i=0; i<object_count; ++i) {
    if((mask & LD_BIT(i)) && objects[i].tls_id) { ld_runtime.modules[objects[i].tls_id-1] = objects[i].tls; }
  }
  __atomic_store_n(&ld_runtime.generation, generation, __ATOMIC_RELEASE);
}
