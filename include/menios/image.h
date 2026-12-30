#ifndef MENIOS_IMAGE_H
#define MENIOS_IMAGE_H

#include <stdint.h>
#include <stddef.h>

#define MENIOS_IMAGE_MAX_SEGMENTS 64
#define MENIOS_IMAGE_MAX_FILE (32u * 1024u * 1024u)

typedef struct {
  uint64_t offset; // Byte displacement from the image base.
  uint64_t memory_size;
  uint64_t file_offset;
  uint64_t file_size;
  uint32_t prot;
  uint32_t reserved;
} menios_image_segment_t;

#ifdef __cplusplus
extern "C" {
#endif
void* menios_map_image(int fd, void* hint, size_t span, size_t alignment,
                       const menios_image_segment_t* segments, size_t count);
#ifdef __cplusplus
}
#endif
#endif
