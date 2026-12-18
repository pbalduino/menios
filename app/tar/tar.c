#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool octal(const unsigned char* p, size_t n, uint64_t* out) {
  uint64_t value = 0;
  while(n && *p==' ') { ++p; --n; }
  if(!n || *p<'0' || *p>'7') { return false; }
  while(n && *p>='0' && *p<='7') {
    value = value*8 + (*p++-'0');
    --n;
  }
  while(n--) { if(*p && *p!=' ') { return false; } ++p; }
  *out=value;
  return true;
}

static bool directory(const char* path) {
  struct stat st;
  if(!lstat(path,&st)) { return S_ISDIR(st.st_mode); }
  return errno==ENOENT && mkdir(path,0755)==0;
}

// Refuse absolute paths and parent components. Check each ancestor with lstat.
static bool prepare(char* path, bool is_dir) {
  if(!*path || *path=='/') { return false; }
  for(char* p=path; *p;) {
    char* end=strchr(p,'/');
    if(end) { *end=0; }
    if(!strcmp(p,"..") || (*p && (end || is_dir) && !directory(path))) { return false; }
    if(!end) { break; }
    *end='/';
    p=end+1;
  }
  return true;
}

static bool unpack(FILE* f, bool extract) {
  unsigned char block[512], zero[512]={0};
  while(fread(block,1,sizeof(block),f)==sizeof(block)) {
    if(!memcmp(block,zero,512)) {
      return fread(block,1,512,f)==512 && !memcmp(block,zero,512);
    }
    uint64_t expected, size, mode, sum=0;
    for(unsigned i=0;i<512;++i) { sum += i>=148 && i<156 ? ' ' : block[i]; }
    if(memcmp(block+257,"ustar",5) || !octal(block+148,8,&expected) || sum!=expected ||
       !octal(block+124,12,&size) || !octal(block+100,8,&mode)) { return false; }
    size_t prefix=strnlen((char*)block+345,155), name=strnlen((char*)block,100);
    char path[257];
    if(!name || prefix+!!prefix+name>=sizeof(path)) { return false; }
    memcpy(path,block+345,prefix);
    if(prefix) { path[prefix++]='/'; }
    memcpy(path+prefix,block,name);
    path[prefix+name]=0;
    char type=block[156];
    bool dir=type=='5';
    int fd=-1;
    if(!extract) { puts(path); }
    else {
      if((!dir && type && type!='0') || (dir && size) || !prepare(path,dir)) { return false; }
      if(!dir) {
        fd=open(path,O_CREAT|O_EXCL|O_WRONLY,(unsigned)mode & 0777);
        if(fd<0) { perror(path); return false; }
      }
    }
    bool ok=true;
    while(size && ok) {
      unsigned n=size<512 ? (unsigned)size : 512;
      ok=fread(block,1,512,f)==512;
      for(unsigned pos=0; ok && fd>=0 && pos<n;) {
        ssize_t w=write(fd,block+pos,n-pos);
        if(w<0 && errno==EINTR) { continue; }
        if(w<=0) { ok=false; break; }
        pos+=(unsigned)w;
      }
      size-=n;
    }
    if(fd>=0 && close(fd)) { ok=false; }
    if(!ok) { if(fd>=0) { unlink(path); } return false; }
  }
  return false;
}

int main(int argc,char** argv) {
  bool list=false, extract=false;
  const char* archive=NULL;
  for(int i=1;i<argc;++i) {
    const char* p=argv[i];
    if(*p=='-') { ++p; }
    for(;*p;++p) {
      if(*p=='t') { list=true; }
      else if(*p=='x') { extract=true; }
      else if(*p=='f' && !p[1] && !archive && i+1<argc) { archive=argv[++i]; }
      else { goto usage; }
    }
  }
  if(list==extract) {
usage:
    fputs("usage: tar -t|-x [-f archive]\n",stderr); return 1;
  }
  FILE* f=archive && strcmp(archive,"-") ? fopen(archive,"rb") : stdin;
  if(!f) { perror(archive); return 1; }
  bool ok=unpack(f,extract);
  if(f!=stdin) { fclose(f); }
  if(!ok) { fputs("tar: failed to process ustar archive\n",stderr); }
  return !ok || fflush(stdout)!=0;
}
