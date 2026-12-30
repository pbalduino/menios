// Exercise the same metadata and graph code as the freestanding interpreter.
// The failure paths here use only write(2) and exit(2), shared Linux ABI numbers.
#include "../../user/ld/loader.c"

static int relocate_fixture(const char* mode) {
  // Link-time addresses are offsets from this synthetic object's base.
  struct {
    ld_rela_t rela;
    uint64_t dest;
  } image = {.rela = {.offset=sizeof(ld_rela_t), .info=8, .addend=-7}};
  ld_object_t* o = objects;
  strcpy(o->path, "relocation-fixture");
  o->bias = (uintptr_t)&image - 8;
  image.rela.offset += 8;
  o->ph[0] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=8, .p_memsz=sizeof(ld_rela_t), .p_flags=PF_R};
  o->ph[1] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=image.rela.offset, .p_memsz=8, .p_flags=PF_R|PF_W};
  o->phnum = 2;
  o->tags[DT_RELA] = 8; o->tags[DT_RELASZ] = o->tags[DT_RELAENT] = sizeof(ld_rela_t);
  if(!strcmp(mode, "reloc-target")) { image.rela.offset = 8; }
  if(!strcmp(mode, "reloc-size")) { ++o->tags[DT_RELASZ]; }
  if(!strcmp(mode, "reloc-index")) { image.rela.info = (1ull<<32) | 1; }
  if(!strcmp(mode, "reloc-type")) { image.rela.info = 37; }
  object_count = order_count = 1;
  ld_relocate();
  return image.dest != o->bias-7;
}

static char hook_trace[10];
static size_t nhooks;
static void initialize_one(void) { hook_trace[nhooks++] = 'I'; ld_initialize(); }
static void finalize_one(void) { hook_trace[nhooks++] = 'F'; ld_finalize(); }
static int lifecycle_fixture(const char* mode) {
  ld_object_t* o = objects;
  strcpy(o->path, "hook-fixture");
  uintptr_t array[] = {(uintptr_t)initialize_one};
  o->ph[0] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=(uintptr_t)array, .p_memsz=sizeof(array), .p_flags=PF_R};
  o->ph[1] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=(uintptr_t)initialize_one, .p_memsz=1, .p_flags=PF_R|PF_X};
  o->ph[2] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=(uintptr_t)finalize_one, .p_memsz=1, .p_flags=PF_R|PF_X};
  o->phnum = 3;
  o->tags[DT_INIT_ARRAY] = (uintptr_t)array;
  o->tags[DT_INIT_ARRAYSZ] = sizeof(array);
  o->tags[DT_FINI] = (uintptr_t)finalize_one;
  o->seen = (1ull<<DT_INIT_ARRAY) | (1ull<<DT_INIT_ARRAYSZ) | (1ull<<DT_FINI);
  if(!strcmp(mode,"hooks-size")) { ++o->tags[DT_INIT_ARRAYSZ]; }
  if(!strcmp(mode,"hooks-pointer")) { array[0] = (uintptr_t)array; }
  object_count = order_count = 1;
  ld_prepare_hooks();
  ld_initialize(); ld_initialize(); ld_finalize(); ld_finalize();
  return strcmp(hook_trace,"IF") != 0;
}

int main(int argc, char** argv) {
  if(argc != 2) { return 2; }
  if(!strncmp(argv[1], "hooks-", 6)) { return lifecycle_fixture(argv[1]); }
  if(!strncmp(argv[1], "reloc-", 6)) { return relocate_fixture(argv[1]); }
  ld_object_t* root = objects;
  strcpy(root->path, "fixture");
  const char* str = "\0liba.so";
  ld_dyn_t tags[] = {{DT_STRTAB, (uintptr_t)str}, {DT_STRSZ, 9}, {DT_NEEDED, 1}, {DT_NULL, 0}};
  root->ph[0] = (Elf64_Phdr){.p_type=PT_DYNAMIC, .p_vaddr=(uintptr_t)tags, .p_filesz=sizeof(tags)};
  root->ph[1] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=(uintptr_t)tags, .p_memsz=sizeof(tags), .p_flags=PF_R};
  root->ph[2] = (Elf64_Phdr){.p_type=PT_LOAD, .p_vaddr=(uintptr_t)str, .p_memsz=9, .p_flags=PF_R};
  root->phnum = 3;
  if(!strcmp(argv[1], "truncated")) { root->ph[0].p_filesz--; }
  if(!strcmp(argv[1], "unterminated")) { root->ph[0].p_filesz -= sizeof(*tags); }
  if(!strcmp(argv[1], "strings")) { tags[1].value = 128; }
  if(!strcmp(argv[1], "unsupported")) { tags[0].tag = DT_TEXTREL; }
  read_dynamic(root);
  if(strcmp(ld_string(root, root->needed[0]), "liba.so")) { return 1; }
  object_count = 4;
  root->ndep = 2; root->deps[0] = 1; root->deps[1] = 2;
  objects[1].ndep = objects[2].ndep = 1;
  objects[1].deps[0] = objects[2].deps[0] = 3;
  if(!strcmp(argv[1], "cycle")) { objects[3].ndep = 1; objects[3].deps[0] = 1; }
  visit(0);
  return !(order_count == 4 && order[0] == 3 && order[1] == 1 && order[2] == 2 && order[3] == 0 &&
           !directory_ok("relative",8) && !directory_ok("/a/../b",7) && directory_ok("/usr/lib",8));
}
