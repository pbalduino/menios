#include <kernel/user/elf_loader.h>

#include <kernel/mem.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/vm_region.h>
#include <kernel/vm.h>
#include <string.h>

#include <menios/elf64.h>
#include <menios/elf_plan.h>
#include <errno.h>
#include <kernel/heap.h>
#include <kernel/fs/vfs/vfs.h>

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

  if((hdr->e_type != ET_EXEC && hdr->e_type != ET_DYN) || hdr->e_machine != EM_X86_64 || hdr->e_version != EV_CURRENT) {
    serial_printf("ELF: unsupported type/machine/version\n");
    return false;
  }

  if(hdr->e_phoff == 0 || hdr->e_phoff % 8 || hdr->e_phentsize != sizeof(Elf64_Phdr)) {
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
  if(!elf_validate(hdr, size) || hdr->e_type != ET_EXEC) { return false; }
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

static int load_dynamic(proc_info_p proc, const void* bytes, size_t size, bool interpreter,
                        elf_startup_t* info) {
  const Elf64_Ehdr* h = bytes;
  elf_plan_t plan;
  if(!elf_dynamic_plan(bytes, size, PAGE_SIZE, true, &plan) || plan.interp == interpreter ||
     (interpreter && h->e_type != ET_DYN)) { return -ENOEXEC; }
  vm_backing_t* backing = vm_backing_create(bytes, size);
  if(!backing) { return -ENOMEM; }
  bool fixed = h->e_type == ET_EXEC;
  long base = vm_image_map(proc, fixed ? plan.origin : 0, plan.span, plan.alignment,
                           plan.segments, plan.count, backing, fixed);
  vm_backing_unref(backing);
  if(base < 0) { return base; }
  uintptr_t bias = (uintptr_t)base - plan.origin;
  info->entry = bias + plan.entry;
  if(interpreter) { info->interp_bias = bias; }
  else {
    info->main_entry = info->entry;
    info->main_bias = bias;
    info->phnum = h->e_phnum;
    info->phdr = bias + plan.phdr;
  }
  return 0;
}

int elf64_load_exec(proc_info_p proc, const void* bytes, size_t size, elf_startup_t* info) {
  const Elf64_Ehdr* h = bytes;
  if(!elf_validate(h, size)) { return -ENOEXEC; }
  const Elf64_Phdr* ph = (const void*)((const char*)bytes + h->e_phoff);
  bool dynamic = h->e_type == ET_DYN;
  for(size_t i = 0; i < h->e_phnum; ++i) {
    if(ph[i].p_type == PT_INTERP || ph[i].p_type == PT_DYNAMIC) { dynamic = true; }
  }
  *info = (elf_startup_t){.dynamic=dynamic};
  if(!dynamic) {
    return elf64_load_image(proc, proc->address_space_root, bytes, size, &info->entry) ? 0 : -ENOEXEC;
  }
  int rc = load_dynamic(proc, bytes, size, false, info);
  if(rc) { return rc; }
  void* interpreter = NULL;
  size_t length = 0;
  rc = vfs_read_interpreter(MENIOS_INTERP, MENIOS_IMAGE_MAX_FILE, &interpreter, &length);
  if(!rc) { rc = load_dynamic(proc, interpreter, length, true, info); }
  if(interpreter) { kfree(interpreter); }
  return rc; // The exec staging root owns both images, including on failure.
}
