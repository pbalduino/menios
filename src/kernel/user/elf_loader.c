#include <kernel/user/elf_loader.h>

#include <kernel/mem.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/vm_region.h>
#include <kernel/vm.h>
#include <string.h>

#define ELF_MAGIC0 0x7f
#define ELF_MAGIC1 'E'
#define ELF_MAGIC2 'L'
#define ELF_MAGIC3 'F'
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define EV_CURRENT 1
#define ELFOSABI_SYSV 0
#define ET_EXEC 2
#define EM_X86_64 62

#define PT_LOAD 1

#define PF_X 0x1
#define PF_W 0x2
#define PF_R 0x4

typedef struct {
  unsigned char e_ident[16];
  uint16_t e_type;
  uint16_t e_machine;
  uint32_t e_version;
  uint64_t e_entry;
  uint64_t e_phoff;
  uint64_t e_shoff;
  uint32_t e_flags;
  uint16_t e_ehsize;
  uint16_t e_phentsize;
  uint16_t e_phnum;
  uint16_t e_shentsize;
  uint16_t e_shnum;
  uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct {
  uint32_t p_type;
  uint32_t p_flags;
  uint64_t p_offset;
  uint64_t p_vaddr;
  uint64_t p_paddr;
  uint64_t p_filesz;
  uint64_t p_memsz;
  uint64_t p_align;
} Elf64_Phdr;

static bool elf_validate(const Elf64_Ehdr* hdr, size_t size) {
  if(size < sizeof(Elf64_Ehdr)) {
    serial_printf("ELF: header too small\n");
    return false;
  }

  if(hdr->e_ident[0] != ELF_MAGIC0 ||
     hdr->e_ident[1] != ELF_MAGIC1 ||
     hdr->e_ident[2] != ELF_MAGIC2 ||
     hdr->e_ident[3] != ELF_MAGIC3) {
    serial_printf("ELF: invalid magic\n");
    return false;
  }

  if(hdr->e_ident[4] != ELFCLASS64 || hdr->e_ident[5] != ELFDATA2LSB) {
    serial_printf("ELF: unsupported class/data\n");
    return false;
  }

  if(hdr->e_type != ET_EXEC || hdr->e_machine != EM_X86_64 || hdr->e_version != EV_CURRENT) {
    serial_printf("ELF: unsupported type/machine/version\n");
    return false;
  }

  if(hdr->e_phoff == 0 || hdr->e_phentsize != sizeof(Elf64_Phdr)) {
    serial_printf("ELF: invalid program header table\n");
    return false;
  }

  if(hdr->e_phnum == 0) {
    serial_printf("ELF: no program headers\n");
    return false;
  }

  if(hdr->e_phoff > size || hdr->e_phnum > (size - hdr->e_phoff) / sizeof(Elf64_Phdr)) {
    serial_printf("ELF: program header table exceeds image size\n");
    return false;
  }

  return true;
}

static bool segment_in_layout(const Elf64_Phdr* ph, bool compact) {
  uint64_t start, limit;
  if(compact || (ph->p_flags & PF_X)) {
    start = VM_TEXT_BASE;
    limit = VM_RODATA_BASE - VM_LAYOUT_GUARD;
    if(!compact && (ph->p_flags & PF_W)) { return false; }
  } else if(ph->p_flags & PF_W) {
    start = VM_DATA_BASE;
    limit = VM_IMAGE_LIMIT;
  } else {
    start = VM_RODATA_BASE;
    limit = VM_DATA_BASE - VM_LAYOUT_GUARD;
  }
  return ph->p_vaddr >= start && ph->p_vaddr < limit && ph->p_memsz <= limit - ph->p_vaddr;
}

static bool reserve_segment(proc_info_p proc, vm_backing_t* backing,
                            size_t size, const Elf64_Phdr* phdr, bool compact) {
  if(phdr->p_memsz == 0) { return phdr->p_filesz == 0; }
  if(phdr->p_filesz > phdr->p_memsz || phdr->p_offset > size ||
     phdr->p_filesz > size - phdr->p_offset || !segment_in_layout(phdr, compact)) {
    return false;
  }
  virt_addr_t base = phdr->p_vaddr & ~((virt_addr_t)PAGE_SIZE - 1);
  size_t length = phdr->p_vaddr - base + phdr->p_memsz;
  if(length > SIZE_MAX - (PAGE_SIZE - 1)) { return false; }
  length = (length + PAGE_SIZE - 1) & ~((size_t)PAGE_SIZE - 1);
  uint32_t flags = VM_REGION_FLAG_USER | VM_REGION_FLAG_LAZY;
  if(phdr->p_flags & PF_R) { flags |= VM_REGION_FLAG_READ; }
  if(phdr->p_flags & PF_W) { flags |= VM_REGION_FLAG_WRITE; }
  if(phdr->p_flags & PF_X) { flags |= VM_REGION_FLAG_EXEC; }
  vm_region_type_t type = (phdr->p_flags & PF_X) ? VM_REGION_TEXT :
                         !(phdr->p_flags & PF_W) ? VM_REGION_RODATA :
                         phdr->p_filesz == 0 ? VM_REGION_BSS : VM_REGION_DATA;
  vm_region_t* region = vm_region_add(proc, base, length, type, flags);
  if(!region) { return false; }
  if(phdr->p_filesz != 0 &&
     !vm_region_set_backing(region, backing, phdr->p_vaddr, phdr->p_offset, phdr->p_filesz)) {
    vm_region_remove(proc, region);
    return false;
  }
  return true;
}

bool elf64_load_image(proc_info_p proc, phys_addr_t root_phys, const void* image_ptr,
                       size_t size, uint64_t* entry_out) {
  if(proc == NULL || image_ptr == NULL || size == 0 || root_phys == 0 ||
     root_phys != proc->address_space_root) {
    return false;
  }
  const uint8_t* image = image_ptr;
  const Elf64_Ehdr* hdr = (const Elf64_Ehdr*)image;
  if(!elf_validate(hdr, size)) { return false; }
  vm_backing_t* backing = vm_backing_create(image, size);
  if(backing == NULL) { return false; }
  size_t processed = 0;
  const Elf64_Phdr* phdrs = (const Elf64_Phdr*)(image + hdr->e_phoff);
  // Earlier SDK binaries place all segments together at 4 MiB.
  bool compact = true;
  for(uint16_t i = 0; i < hdr->e_phnum; i++) {
    if(phdrs[i].p_type == PT_LOAD && phdrs[i].p_memsz && phdrs[i].p_vaddr >= VM_RODATA_BASE) {
      compact = false;
      break;
    }
  }
  bool valid_entry = false;
  for(; processed < hdr->e_phnum; ++processed) {
    const Elf64_Phdr* ph = &phdrs[processed];
    if(ph->p_type != PT_LOAD) { continue; }
    if(!reserve_segment(proc, backing, size, ph, compact)) { goto fail; }
    if((ph->p_flags & PF_X) && hdr->e_entry >= ph->p_vaddr &&
       hdr->e_entry - ph->p_vaddr < ph->p_memsz) {
      valid_entry = true;
    }
  }
  if(!valid_entry) { goto fail; }
  vm_backing_unref(backing);
  if(entry_out) { *entry_out = hdr->e_entry; }
  return true;
fail:
  // Every earlier nonempty LOAD was inserted by this call, in header order.
  while(processed) {
    const Elf64_Phdr* ph = &phdrs[--processed];
    if(ph->p_type == PT_LOAD && ph->p_memsz) {
      vm_region_remove(proc, vm_region_find(proc, ph->p_vaddr));
    }
  }
  vm_backing_unref(backing);
  return false;
}
