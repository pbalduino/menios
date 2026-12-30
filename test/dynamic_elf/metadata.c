// Exercise the same metadata and graph code as the freestanding interpreter.
// The failure paths here use only write(2) and exit(2), shared Linux ABI numbers.
#include "../../user/ld/loader.c"

int main(int argc, char** argv) {
  if(argc != 2) { return 2; }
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
