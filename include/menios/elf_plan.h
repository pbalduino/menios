#ifndef MENIOS_ELF_PLAN_H
#define MENIOS_ELF_PLAN_H

#include <menios/elf64.h>
#include <menios/image.h>
#include <sys/mman.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
  menios_image_segment_t segments[MENIOS_IMAGE_MAX_SEGMENTS];
  size_t count, span, alignment;
  uint64_t origin, entry, phdr;
  bool interp;
} elf_plan_t;

// Applies to dynamic images only. Static SDK executables retain their older
// layout rules. Inputs are bounded kernel/loader-owned snapshots.
static inline bool elf_dynamic_plan(const void* bytes, size_t size, size_t page,
                                    bool require_entry, elf_plan_t* plan) {
  const Elf64_Ehdr* h = bytes;
  if(size < sizeof(*h) || memcmp(h->e_ident, "\177ELF\2\1\1", 7) ||
     h->e_machine != EM_X86_64 || h->e_version != EV_CURRENT ||
     (h->e_type != ET_EXEC && h->e_type != ET_DYN) ||
     h->e_ehsize != sizeof(*h) || h->e_phentsize != sizeof(Elf64_Phdr) ||
     h->e_phoff % 8 || h->e_phoff < sizeof(*h) || h->e_phoff > size || !h->e_phnum ||
     h->e_phnum > MENIOS_ELF_MAX_PHDRS || h->e_phnum > (size - h->e_phoff)/sizeof(Elf64_Phdr)) { return false; }
  const Elf64_Phdr* ph = (const void*)((const char*)bytes + h->e_phoff);
  *plan = (elf_plan_t){.alignment = page};
  bool has_entry = false, has_headers = false;
  uint64_t end = 0;
  for(size_t i = 0; i < h->e_phnum; ++i) {
    const Elf64_Phdr* p = ph + i;
    if(p->p_offset > size || p->p_filesz > size - p->p_offset) { return false; }
    if(p->p_type == PT_INTERP) {
      if(plan->interp || p->p_filesz != sizeof(MENIOS_INTERP) ||
         memcmp((const char*)bytes + p->p_offset, MENIOS_INTERP, sizeof(MENIOS_INTERP))) { return false; }
      plan->interp = true;
    }
    if(p->p_type != PT_LOAD) { continue; }
    if(p->p_filesz > p->p_memsz) { return false; }
    if(!p->p_memsz) { continue; }
    uint64_t align = p->p_align;
    if((align && (align & (align-1))) || align > (1u<<30) ||
       (p->p_offset ^ p->p_vaddr) % (align > page ? align : page) ||
       p->p_vaddr >= (1ull<<47) || p->p_memsz > (1ull<<47) - p->p_vaddr ||
       !(p->p_flags & PF_R) || (p->p_flags & ~(PF_R|PF_W|PF_X)) ||
       ((p->p_flags & PF_W) && (p->p_flags & PF_X)) ||
       plan->count >= MENIOS_IMAGE_MAX_SEGMENTS) { return false; }
    uint64_t start = p->p_vaddr & ~(page - 1);
    if(plan->count && start < end) { return false; }
    end = (p->p_vaddr + p->p_memsz + page - 1) & ~(page - 1);
    if(!plan->count) { plan->origin = start; }
    if(align > plan->alignment) { plan->alignment = align; }
    plan->segments[plan->count++] = (menios_image_segment_t){
      .offset=p->p_vaddr, .memory_size=p->p_memsz, .file_offset=p->p_offset,
      .file_size=p->p_filesz, .prot=PROT_READ | ((p->p_flags & PF_W) ? PROT_WRITE : 0) |
                                               ((p->p_flags & PF_X) ? PROT_EXEC : 0)
    };
    if((p->p_flags & PF_X) && h->e_entry >= p->p_vaddr && h->e_entry - p->p_vaddr < p->p_filesz) {
      has_entry = true;
    }
    if(p->p_offset <= h->e_phoff && h->e_phoff - p->p_offset <= p->p_filesz &&
       h->e_phnum * sizeof(*ph) <= p->p_filesz - (h->e_phoff - p->p_offset)) {
      plan->phdr = p->p_vaddr + (h->e_phoff - p->p_offset);
      has_headers = true;
    }
  }
  if(!plan->count || !has_headers || (require_entry && !has_entry)) { return false; }
  plan->origin &= ~(plan->alignment - 1);
  plan->span = end - plan->origin;
  plan->entry = h->e_entry;
  for(size_t i = 0; i < plan->count; ++i) { plan->segments[i].offset -= plan->origin; }
  return true;
}

#endif
