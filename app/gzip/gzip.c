#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <zlib.h>

static voidpf allocate(voidpf unused, uInt n, uInt size) { (void)unused; return calloc(n,size); }
static void release(voidpf unused, voidpf p) { (void)unused; free(p); }

// The gzip wrapper checks each member's CRC and uncompressed size.
static int unpack(FILE* file) {
  static unsigned char input[8192], output[8192];
  z_stream z = {.zalloc=allocate,.zfree=release};
  if(inflateInit2(&z, 15+16) != Z_OK) { return 1; }
  int complete = 0, ok = 1;
  for(;;) {
    if(!z.avail_in) {
      z.next_in = input;
      z.avail_in = fread(input,1,sizeof(input),file);
      if(!z.avail_in) { ok = complete && !ferror(file); break; }
    }
    if(complete && inflateReset(&z) != Z_OK) { ok = 0; break; }
    z.next_out = output;
    z.avail_out = sizeof(output);
    int status = inflate(&z,Z_NO_FLUSH);
    size_t n = sizeof(output)-z.avail_out;
    complete = status == Z_STREAM_END;
    if((!complete && status != Z_OK) || fwrite(output,1,n,stdout) != n) { ok = 0; break; }
  }
  inflateEnd(&z);
  if(!ok) { fputs("gzip: invalid gzip member or I/O error\n",stderr); }
  return !ok;
}

int main(int argc, char** argv) {
  int decode = strstr(argv[0],"gunzip") != NULL;
  int i = 1;
  for(; i < argc && argv[i][0]=='-' && argv[i][1]; ++i) {
    if(!strcmp(argv[i],"--")) { ++i; break; }
    for(const char* p=argv[i]+1; *p; ++p) {
      if(*p=='d') { decode=1; }
      else if(*p!='c') { decode=0; goto usage; }
    }
  }
  if(!decode) {
usage:
    fputs("usage: gzip -dc [file ...] or gunzip [file ...] (writes stdout)\n",stderr);
    return 1;
  }
  do {
    const char* path = i < argc ? argv[i] : "-";
    FILE* file = strcmp(path,"-") ? fopen(path,"rb") : stdin;
    if(!file) { perror(path); return 1; }
    int err = unpack(file);
    if(file != stdin) { fclose(file); }
    if(err) { return 1; }
  } while(++i < argc);
  return fflush(stdout) != 0;
}
