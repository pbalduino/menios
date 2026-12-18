#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct options { bool fold, invert, number, count; };

static bool matches(const char* s, size_t length, const char* pattern, size_t size, bool fold) {
  if(length < size) { return false; }
  for(size_t i = 0; i <= length-size; ++i) {
    size_t j = 0;
    while(j < size) {
      unsigned char a = s[i+j], b = pattern[j];
      if(fold ? tolower(a) != tolower(b) : a != b) { break; }
      ++j;
    }
    if(j == size) { return true; }
  }
  return false;
}

static int search(FILE* input, const char* label, const char* prefix, const char* pattern, struct options opt) {
  char* line = NULL;
  size_t capacity = 0, size = strlen(pattern);
  unsigned long number = 0, count = 0;
  ssize_t n;
  while((n = getline(&line,&capacity,input)) >= 0) {
    ++number;
    bool newline = line[n-1] == '\n';
    if(matches(line,(size_t)n-newline,pattern,size,opt.fold) == opt.invert) { continue; }
    ++count;
    if(opt.count) { continue; }
    if(prefix) { printf("%s:",prefix); }
    if(opt.number) { printf("%lu:",number); }
    fwrite(line,1,n,stdout);
    if(!newline) { putchar('\n'); }
    if(ferror(stdout)) { break; }
  }
  free(line);
  if(ferror(input)) { perror(label); return 2; }
  if(opt.count) {
    if(prefix) { printf("%s:",prefix); }
    printf("%lu\n",count);
  }
  return count ? 0 : 1;
}

int main(int argc, char** argv) {
  struct options options = {0};
  int i = 1;
  for(; i < argc && argv[i][0] == '-' && argv[i][1]; ++i) {
    if(!strcmp(argv[i],"--")) { ++i; break; }
    for(const char* p = argv[i]+1; *p; ++p) {
      switch(*p) {
        case 'i': options.fold = true; break;
        case 'v': options.invert = true; break;
        case 'n': options.number = true; break;
        case 'c': options.count = true; break;
        default: goto usage;
      }
    }
  }
  if(i >= argc) { goto usage; }
  const char* pattern = argv[i++];
  bool many = argc-i > 1, found = false, error = false;
  do {
    const char* name = i < argc ? argv[i] : "-";
    FILE* f = !strcmp(name,"-") ? stdin : fopen(name,"r");
    if(!f) { perror(name); error = true; continue; }
    int rc = search(f,name,many ? name : NULL,pattern,options);
    found |= rc == 0;
    error |= rc == 2;
    if(f != stdin && fclose(f)) { error = true; }
  } while(++i < argc);
  return error || ferror(stdout) || fflush(stdout) ? 2 : !found;
usage:
  fputs("usage: grep [-ivnc] [--] STRING [FILE ...]\n",stderr);
  return 2;
}
