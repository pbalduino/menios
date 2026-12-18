#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct row { unsigned pid, parent; char state; unsigned long seconds, kib; char name[32]; };
static int by_pid(const void* a,const void* b) {
  unsigned left=((const struct row*)a)->pid,right=((const struct row*)b)->pid;
  return (left>right)-(left<right);
}

int main(int argc,char** argv) {
  long filter=-1;
  int full=0;
  for(int i=1;i<argc;++i) {
    if(!strcmp(argv[i],"--help")) { puts("usage: ps [-e] [-f|-l|aux] [-p PID]"); return 0; }
    if(!strcmp(argv[i],"-p") && i+1<argc) {
      char* end; filter=strtol(argv[++i],&end,10);
      if(*end || !*argv[i] || filter<0) { return 1; }
    } else if(!strcmp(argv[i],"-e") || !strcmp(argv[i],"-A")) { continue; }
    else if(!strcmp(argv[i],"-f") || !strcmp(argv[i],"-l") || !strcmp(argv[i],"aux") ||
            !strcmp(argv[i],"-aux") || !strcmp(argv[i],"-ef")) { full=1; }
    else { fputs("ps: try ps --help\n",stderr); return 1; }
  }
  FILE* f=fopen("/proc/processes","r");
  if(!f) { perror("ps"); return 1; }
  struct row* rows=NULL; size_t count=0;
  char line[160];
  while(fgets(line,sizeof(line),f)) {
    struct row row={0};
    if(sscanf(line,"%u %u %c %lu %lu %31s",&row.pid,&row.parent,&row.state,&row.seconds,&row.kib,row.name)!=6) {
      fputs("ps: invalid process record\n",stderr); fclose(f); free(rows); return 1;
    }
    if(filter>=0 && (unsigned long)filter!=row.pid) { continue; }
    struct row* data=realloc(rows,(count+1)*sizeof(row));
    if(!data) { fclose(f); free(rows); return 1; }
    rows=data; rows[count++]=row;
  }
  int err=ferror(f);
  fclose(f);
  if(count) { qsort(rows,count,sizeof(*rows),by_pid); }
  puts(full ? "  PID  PPID STAT    CPU(s)      KiB CMD" : "  PID  PPID STAT CMD");
  for(size_t i=0;i<count;++i) {
    struct row* r=rows+i;
    printf("%5u %5u %c    ",r->pid,r->parent,r->state);
    if(full) { printf("%8lu %8lu ",r->seconds,r->kib); }
    puts(r->name);
  }
  free(rows);
  return err || !count || fflush(stdout);
}
