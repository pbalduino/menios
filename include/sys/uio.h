#ifndef MENIOS_INCLUDE_SYS_UIO_H
#define MENIOS_INCLUDE_SYS_UIO_H
#include <stddef.h>
struct iovec { void* iov_base; size_t iov_len; };
#define IOV_MAX 16
#endif
