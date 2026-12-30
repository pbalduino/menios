#ifndef MENIOS_STDIO_INTERNAL_H
#define MENIOS_STDIO_INTERNAL_H

#include <stddef.h>
#include <sys/types.h>

struct _IO_FILE {
  int           fd;
  unsigned int  flags;
  unsigned char*buffer;
  size_t        buffer_size;
  size_t        buffer_pos;
  size_t        buffer_end;
  off_t         offset;
  int           error_number;
  int           last_op;
  int           buffering;
  pid_t         child;
  void*         lock_owner;
  unsigned      lock_depth;
  int           orientation;
  unsigned      pushback_count;
  unsigned char pushback[8];
  struct _IO_FILE* next_open;
};

#endif /* MENIOS_STDIO_INTERNAL_H */
