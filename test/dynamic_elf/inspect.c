#include <stddef.h>
#include <menios/elf64.h>
#include <stdint.h>

uintptr_t inspect_stack(const uintptr_t* sp) {
  if(((uintptr_t)sp & 15) || sp[0] != 2 || !sp[1] || !sp[2] || sp[3]) { return 0; }
  const char* arg = (const void*)sp[2];
  if(arg[0] != 'o' || arg[1] != 'k' || arg[2]) { return 0; }
  const uintptr_t* p = sp + 4;
  while(*p) { ++p; }
  uintptr_t entry = 0, base = 0, pages = 0, count = 0, entsize = 0;
  const Elf64_Phdr* ph = 0;
  for(++p; *p; p += 2) {
    switch(p[0]) {
      case AT_ENTRY: entry = p[1]; break;
      case AT_BASE: base = p[1]; break;
      case AT_PHDR: ph = (const void*)p[1]; break;
      case AT_PHNUM: count = p[1]; break;
      case AT_PHENT: entsize = p[1]; break;
      case AT_PAGESZ: pages = p[1]; break;
    }
  }
  if(!base || !ph || entsize != sizeof(*ph) || pages != 4096) { return 0; }
  for(size_t i = 0; i < count; ++i) { if(ph[i].p_type == PT_INTERP) { return entry; } }
  return 0;
}
