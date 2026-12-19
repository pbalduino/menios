#include "locale_internal.h"
#include <assert.h>
#ifndef MENIOS_KERNEL
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#endif
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <types.h>

#ifdef MENIOS_KERNEL
#include <kernel/serial.h>

static inline int memcpy_is_canonical(uintptr_t addr) {
  return ((addr >> 47) == 0ull) || ((addr >> 47) == 0x1ffffull);
}
#endif

#ifndef MENIOS_KERNEL
static const char* const error_messages[] = {
  [0] = "Success",
  [EPERM] = "Operation not permitted",
  [ENOENT] = "No such file or directory",
  [ESRCH] = "No such process",
  [EINTR] = "Interrupted system call",
  [EIO] = "I/O error",
  [ENXIO] = "No such device or address",
  [E2BIG] = "Arg list too long",
  [ENOEXEC] = "Exec format error",
  [EBADF] = "Bad file number",
  [ECHILD] = "No child processes",
  [EAGAIN] = "Try again",
  [ENOMEM] = "Out of memory",
  [EACCES] = "Permission denied",
  [EFAULT] = "Bad address",
  [ENOTBLK] = "Block device required",
  [EBUSY] = "Device or resource busy",
  [EEXIST] = "File exists",
  [EXDEV] = "Cross-device link",
  [ENODEV] = "No such device",
  [ENOTDIR] = "Not a directory",
  [EISDIR] = "Is a directory",
  [EINVAL] = "Invalid argument",
  [ENFILE] = "File table overflow",
  [EMFILE] = "Too many open files",
  [ENOTTY] = "Not a typewriter",
  [ETXTBSY] = "Text file busy",
  [EFBIG] = "File too large",
  [ENOSPC] = "No space left on device",
  [ESPIPE] = "Illegal seek",
  [EROFS] = "Read-only file system",
  [EMLINK] = "Too many links",
  [EPIPE] = "Broken pipe",
  [EDOM] = "Math argument out of domain of func",
  [ERANGE] = "Math result not representable",
  [EDEADLK] = "Resource deadlock would occur",
  [ENAMETOOLONG] = "File name too long",
  [ENOLCK] = "No record locks available",
  [ENOSYS] = "Function not implemented",
  [ENOTEMPTY] = "Directory not empty",
  [ELOOP] = "Too many symbolic links encountered",
  [EWOULDBLOCK] = "Operation would block",
  [ENOMSG] = "No message of desired type",
  [EIDRM] = "Identifier removed",
  [ECHRNG] = "Channel number out of range",
  [EL2NSYNC] = "Level 2 not synchronized",
  [EL3HLT] = "Level 3 halted",
  [EL3RST] = "Level 3 reset",
  [ELNRNG] = "Link number out of range",
  [EUNATCH] = "Protocol driver not attached",
  [ENOCSI] = "No CSI structure available",
  [EL2HLT] = "Level 2 halted",
  [EBADE] = "Invalid exchange",
  [EBADR] = "Invalid request descriptor",
  [EXFULL] = "Exchange full",
  [ENOANO] = "No anode",
  [EBADRQC] = "Invalid request code",
  [EBADSLT] = "Invalid slot",
  [EDEADLOCK] = "File locking deadlock error",
  [EBFONT] = "Bad font file format",
  [ENOSTR] = "Device not a stream",
  [ENODATA] = "No data available",
  [ETIME] = "Timer expired",
  [ENOSR] = "Out of streams resources",
  [ENONET] = "Machine is not on the network",
  [ENOPKG] = "Package not installed",
  [EREMOTE] = "Object is remote",
  [ENOLINK] = "Link has been severed",
  [EADV] = "Advertise error",
  [ESRMNT] = "Srmount error",
  [ECOMM] = "Communication error on send",
  [EPROTO] = "Protocol error",
  [EMULTIHOP] = "Multihop attempted",
  [EDOTDOT] = "RFS specific error",
  [EBADMSG] = "Not a data message",
  [EOVERFLOW] = "Value too large for defined data type",
  [ENOTUNIQ] = "Name not unique on network",
  [EBADFD] = "File descriptor in bad state",
  [EREMCHG] = "Remote address changed",
  [ELIBACC] = "Can not access a needed shared library",
  [ELIBBAD] = "Accessing a corrupted shared library",
  [ELIBSCN] = ".lib section in a.out corrupted",
  [ELIBMAX] = "Attempting to link in too many shared libraries",
  [ELIBEXEC] = "Cannot exec a shared library directly",
  [EILSEQ] = "Illegal byte sequence",
  [ERESTART] = "Interrupted system call should be restarted",
  [ESTRPIPE] = "Streams pipe error",
  [EUSERS] = "Too many users",
  [ENOTSOCK] = "Socket operation on non-socket",
  [EDESTADDRREQ] = "Destination address required",
  [EMSGSIZE] = "Message too long",
  [EPROTOTYPE] = "Protocol wrong type for socket",
  [ENOPROTOOPT] = "Protocol not available",
  [EPROTONOSUPPORT] = "Protocol not supported",
  [ESOCKTNOSUPPORT] = "Socket type not supported",
  [EOPNOTSUPP] = "Operation not supported on transport endpoint",
  [EPFNOSUPPORT] = "Protocol family not supported",
  [EAFNOSUPPORT] = "Address family not supported by protocol",
  [EADDRINUSE] = "Address already in use",
  [EADDRNOTAVAIL] = "Cannot assign requested address",
  [ENETDOWN] = "Network is down",
  [ENETUNREACH] = "Network is unreachable",
  [ENETRESET] = "Network dropped connection because of reset",
  [ECONNABORTED] = "Software caused connection abort",
  [ECONNRESET] = "Connection reset by peer",
  [ENOBUFS] = "No buffer space available",
  [EISCONN] = "Transport endpoint is already connected",
  [ENOTCONN] = "Transport endpoint is not connected",
  [ESHUTDOWN] = "Cannot send after transport endpoint shutdown",
  [ETOOMANYREFS] = "Too many references: cannot splice",
  [ETIMEDOUT] = "Connection timed out",
  [ECONNREFUSED] = "Connection refused",
  [EHOSTDOWN] = "Host is down",
  [EHOSTUNREACH] = "No route to host",
  [EALREADY] = "Operation already in progress",
  [EINPROGRESS] = "Operation now in progress",
  [ESTALE] = "Stale NFS file handle",
  [EUCLEAN] = "Structure needs cleaning",
  [ENOTNAM] = "Not a XENIX named type file",
  [ENAVAIL] = "No XENIX semaphores available",
  [EISNAM] = "Is a named type file",
  [EREMOTEIO] = "Remote I/O error",
};

static const char* error_message(int error) {
  if(error < 0 || (size_t)error >= sizeof(error_messages) / sizeof(error_messages[0])) { return NULL; }
#if !defined(MENIOS_KERNEL) && (!defined(MENIOS_HOST_TEST) || defined(MENIOS_LOCALE_TEST))
  const char *translated = __menios_error_translation(error);
  if(translated) return translated;
#endif
  return error_messages[error];
}

char* strerror(int error) {
  const char* message = error_message(error);
  return (char*)(message ? message : "Unknown error");
}

int strerror_r(int error, char* buf, size_t size) {
  const char* message = error_message(error);
  if(!message) { return EINVAL; }
  size_t length = strlen(message) + 1;
  if(!buf || length > size) { return ERANGE; }
  memcpy(buf, message, length);
  return 0;
}

char* strtok_r(char* str, const char* delimiters, char** next) {
  if(!str) { str = *next; }
  if(!str) { return NULL; }
  str += strspn(str, delimiters);
  if(!*str) { *next = str; return NULL; }
  char* end = str + strcspn(str, delimiters);
  if(*end) { *end++ = 0; }
  *next = end;
  return str;
}

#ifndef MENIOS_HOST_TEST
#include <menios/pthread_internal.h>
#endif
char* strtok(char* str, const char* delimiters) {
#ifdef MENIOS_HOST_TEST
  static _Thread_local char* next;
  return strtok_r(str, delimiters, &next);
#else
  return strtok_r(str, delimiters, &__menios_pthread_context()->tokenizer);
#endif
}

#endif

/**
 * Calculates the length of a null-terminated string.
 *
 * This function computes the number of characters in the string pointed
 * to by 's', excluding the terminating null byte ('\0').
 *
 * @param s Pointer to the null-terminated string to be measured.
 * @return  The number of bytes in the string pointed to by 's'.
 *
 * Note: This function does not check for buffer overruns. Ensure that
 * the input is a valid null-terminated string to avoid undefined behavior.
 */
size_t strlen(const char* s) {
  uint16_t len = 0;

  while(s[len]) {
    len++;
  }

  return len;
}

/**
 * Calculates the length of a string, limited by a maximum length.
 *
 * This function computes the number of characters in the string pointed
 * to by 's', up to a maximum of 'maxlen' characters. It stops counting
 * when either the null terminator is encountered or 'maxlen' characters
 * have been examined, whichever comes first.
 *
 * @param s      Pointer to the string to be measured.
 * @param maxlen Maximum number of characters to examine.
 * @return       The number of characters in the string, not including the
 *               terminating null byte ('\0'), but at most maxlen.
 *
 * Note: If the null terminator is not found within the first 'maxlen'
 * characters, the function will return 'maxlen'.
 */
size_t strnlen(const char* s, size_t maxlen) {
  size_t len = 0;
  while(len < maxlen && s[len]) { ++len; }

  return len;
}

/**
 * Swaps the values of two characters
 * @param a Pointer to the first character
 * @param b Pointer to the second character
 * @return true if swap was successful, false if either pointer is NULL
 */
bool swap(char* a, char* b) {
  if(a == NULL || b == NULL) {
    return false;
  }

  char t = *a;
  *a = *b;
  *b = t;

  return true;
}

char* strstr(const char* haystack, const char* needle) {
  if(haystack == NULL || needle == NULL) {
    return NULL;
  }

  if(*needle == '\0') {
    return (char*)haystack;
  }

  size_t needle_len = strlen(needle);
  if(needle_len == 0) {
    return (char*)haystack;
  }

  for(const char* it = haystack; *it != '\0'; ++it) {
    if(*it != *needle) {
      continue;
    }

    size_t i = 0;
    while(i < needle_len && it[i] == needle[i]) {
      i++;
    }
    if(i == needle_len) {
      return (char*)it;
    }
  }

  return NULL;
}

/**
 * Compares two strings lexicographically
 * @param s1 Pointer to the first string
 * @param s2 Pointer to the second string
 * @return Integer less than, equal to, or greater than zero if s1 is found,
 *         respectively, to be less than, to match, or be greater than s2
 * @note The behavior is undefined if either s1 or s2 is NULL
 */
int	strcmp(const char *s1, const char *s2) {
  for(; *s1 == *s2 && *s1; s1++, s2++){ };
	return *(unsigned char *)s1 - *(unsigned char *)s2;
}

/**
 * Compares up to num characters of two strings lexicographically
 * @param s1 Pointer to the first string
 * @param s2 Pointer to the second string
 * @param num Maximum number of characters to compare
 * @return Integer less than, equal to, or greater than zero if s1 is found,
 *         respectively, to be less than, to match, or be greater than s2
 * @note The behavior is undefined if either s1 or s2 is NULL
 */
int	strncmp(const char *s1, const char *s2, size_t num) {
  for(; num && *s1 == *s2 && *s1; s1++, s2++, num--){
    if(*s1 == '\0') {
      return 0;
    }
  };

  if(num == 0) {
    return 0;
  }

	return *(uint8_t*)s1 - *(uint8_t*)s2;
}

/**
 * Reverses a string in place
 * @param str Array containing the string to be reversed
 * @param length Length of the string
 * @note The behavior is undefined if str is NULL or length is incorrect
 */
void strrev(char str[], int32_t length) {
  int32_t start = 0;
  int32_t end = length -1;
  while(start < end) {
    swap(&str[start], &str[end]);
    start++;
    end--;
  }
}

/**
 * Concatenates n characters from source string to destination string
 * @param dst Pointer to the destination string
 * @param src Pointer to the source string
 * @param size Maximum number of characters to concatenate
 * @return Pointer to the destination string
 * @note The behavior is undefined if either dst or src is NULL
 * @note Ensures null-termination of the resulting string
 */
char*	strncat(char *dst, const char *src, size_t size) {
	if(size != 0) {
		char *d = dst;
		const char *s = src;
		while(*d != 0) d++;
		do {
			if((*d = *s++) == 0) break;
			d++;
		} while(--size != 0);
		*d = 0;
	}

	return dst;
}

/**
 * Concatenates source string to destination string
 * @param dst Pointer to the destination string
 * @param src Pointer to the source string
 * @return Pointer to the destination string
 * @note The behavior is undefined if either dst or src is NULL
 * @note Ensures null-termination of the resulting string
 */
char* strcat(char* dst, const char* src) {
  char* ptr = dst;
  while(*ptr != '\0') {
    ptr++;
  }

  // Append the source string to the destination string
  while(*src != '\0') {
    *ptr = *src;
    ptr++;
    src++;
  }

  *ptr = '\0';

  return dst;
}

/**
 * Copies source string to destination string
 * @param dst Pointer to the destination buffer
 * @param src Pointer to the source string
 * @return Pointer to the destination string
 * @note The behavior is undefined if either dst or src is NULL
 * @note The destination buffer must be large enough to contain the source string
 */
char*	strcpy(char *dst, const char *src) {
  char* original = dst;

  while(*src != '\0') {
    *dst = *src;
    dst++;
    src++;
  }

  *dst = '\0';

  return original;
}

char* strchr(const char* s, int c) {
  if(s == NULL) {
    return NULL;
  }

  unsigned char target = (unsigned char)c;
  while(*s != '\0') {
    if((unsigned char)*s == target) {
      return (char*)s;
    }
    s++;
  }

  if(target == '\0') {
    return (char*)s;
  }

  return NULL;
}

char* strrchr(const char* s, int c) {
  if(s == NULL) {
    return NULL;
  }

  const char* last = NULL;
  unsigned char target = (unsigned char)c;

  while(*s != '\0') {
    if((unsigned char)*s == target) {
      last = s;
    }
    s++;
  }

  if(target == '\0') {
    return (char*)s;
  }

  return (char*)last;
}

char* strpbrk(const char* s, const char* accept) {
  if(s == NULL || accept == NULL) {
    return NULL;
  }

  while(*s != '\0') {
    const char* a = accept;
    while(*a != '\0') {
      if(*a == *s) {
        return (char*)s;
      }
      a++;
    }
    s++;
  }

  return NULL;
}

size_t strspn(const char* s, const char* accept) {
  if(s == NULL || accept == NULL) {
    return 0;
  }

  size_t count = 0;
  while(*s != '\0') {
    const char* a = accept;
    int found = 0;
    while(*a != '\0') {
      if(*a == *s) {
        found = 1;
        break;
      }
      a++;
    }
    if(!found) {
      break;
    }
    count++;
    s++;
  }
  return count;
}

size_t strcspn(const char* s, const char* reject) {
  if(s == NULL || reject == NULL) {
    return 0;
  }

  size_t count = 0;
  while(*s != '\0') {
    const char* r = reject;
    while(*r != '\0') {
      if(*r == *s) {
        return count;
      }
      r++;
    }
    count++;
    s++;
  }
  return count;
}

#if defined(MENIOS_KERNEL) || (defined(MENIOS_HOST_TEST) && !defined(MENIOS_LOCALE_TEST))
int strcoll(const char* s1, const char* s2) {
  return strcmp(s1, s2);
}
#endif

#ifndef MENIOS_KERNEL

char* strdup(const char* s) {
  if(s == NULL) {
    return NULL;
  }

  size_t len = strlen(s);
  char* copy = (char*)malloc(len + 1);
  if(copy == NULL) {
    errno = ENOMEM;
    return NULL;
  }

  memcpy(copy, s, len + 1);
  return copy;
}

char* strndup(const char* s, size_t n) {
  if(s == NULL) {
    return NULL;
  }

  size_t len = strnlen(s, n);
  char* copy = (char*)malloc(len + 1);
  if(copy == NULL) {
    errno = ENOMEM;
    return NULL;
  }

  memcpy(copy, s, len);
  copy[len] = '\0';
  return copy;
}

int strcasecmp(const char* s1, const char* s2) {
  if(s1 == NULL && s2 == NULL) {
    return 0;
  }
  if(s1 == NULL) {
    return -1;
  }
  if(s2 == NULL) {
    return 1;
  }

  while(*s1 != '\0' && *s2 != '\0') {
    unsigned char c1 = (unsigned char)tolower((unsigned char)*s1);
    unsigned char c2 = (unsigned char)tolower((unsigned char)*s2);

    if(c1 != c2) {
      return (int)c1 - (int)c2;
    }

    s1++;
    s2++;
  }

  return (int)(unsigned char)tolower((unsigned char)*s1) -
         (int)(unsigned char)tolower((unsigned char)*s2);
}

int strncasecmp(const char* s1, const char* s2, size_t n) {
  if(n == 0) {
    return 0;
  }

  if(s1 == NULL && s2 == NULL) {
    return 0;
  }
  if(s1 == NULL) {
    return -1;
  }
  if(s2 == NULL) {
    return 1;
  }

  while(n-- > 0) {
    unsigned char c1 = (unsigned char)tolower((unsigned char)*s1++);
    unsigned char c2 = (unsigned char)tolower((unsigned char)*s2++);

    if(c1 != c2) {
      return (int)c1 - (int)c2;
    }

    if(c1 == '\0') {
      return 0;
    }
  }

  return 0;
}

#endif /* !MENIOS_KERNEL */

/**
 * Copies up to size characters from source string to destination buffer
 * @param dst Pointer to the destination buffer
 * @param src Pointer to the source string
 * @param size Maximum number of characters to copy
 * @return Pointer to the destination string
 * @note The behavior is undefined if either dst or src is NULL
 * @note If src is less than size characters, remaining space is filled with nulls
 */
char*	strncpy(char *dst, const char *src, size_t size) {
  size_t i;

  // Copy up to 'num' characters from source to destination
  for(i = 0; i < size && src[i] != '\0'; i++) {
    dst[i] = src[i];
  }

  // If the length of the source is less than 'num', fill the rest with null characters
  for(; i < size; i++) {
    dst[i] = '\0';
  }

  return dst;
}

#ifdef __GNUC__
typedef __attribute__((__may_alias__)) size_t WT;
#define WS (sizeof(WT))
#endif

void* memset(void* dest, int value, size_t count) {
  unsigned char* d = (unsigned char*)dest;
  unsigned char byte = (unsigned char)value;

#ifdef __GNUC__
  WT pattern = 0;
  if(count >= WS) {
    for(size_t i = 0; i < WS; i++) {
      pattern <<= 8;
      pattern |= (WT)byte;
    }

    while(((uintptr_t)d & (WS - 1)) != 0 && count > 0) {
      *d++ = byte;
      count--;
    }

    WT* dw = (WT*)d;
    while(count >= WS) {
      *dw++ = pattern;
      count -= WS;
    }
    d = (unsigned char*)dw;
  }
#endif

  while(count-- > 0) {
    *d++ = byte;
  }

  return dest;
}

void* memcpy(void* dest, const void* src, size_t count) {
  unsigned char* d = (unsigned char*)dest;
  const unsigned char* s = (const unsigned char*)src;

#ifdef MENIOS_KERNEL
  const uintptr_t dest_addr = (uintptr_t)d;
  const uintptr_t src_addr = (uintptr_t)s;
  const uintptr_t kernel_floor = 0xffff800000000000ull;
  if(count != 0 &&
     (!memcpy_is_canonical(dest_addr) || !memcpy_is_canonical(src_addr))) {
    serial_printf("memcpy guard canonical: dest=%p src=%p len=%zu ra0=%p\n",
                  dest,
                  src,
                  count,
                  __builtin_return_address(0));
    return dest;
  }

  if(count != 0 && (dest_addr < kernel_floor || src_addr < kernel_floor)) {
    serial_printf("memcpy low addr: dest=%p src=%p len=%zu ra0=%p\n",
                  dest,
                  src,
                  count,
                  __builtin_return_address(0));
  }
#endif

#ifdef __GNUC__
  if(count >= WS) {
    while(((uintptr_t)d & (WS - 1)) != 0 && count > 0) {
      *d++ = *s++;
      count--;
    }

    if(((uintptr_t)s & (WS - 1)) == 0) {
      WT* dw = (WT*)d;
      const WT* sw = (const WT*)s;
      while(count >= WS) {
        *dw++ = *sw++;
        count -= WS;
      }
      d = (unsigned char*)dw;
      s = (const unsigned char*)sw;
    }
  }
#endif

  while(count-- > 0) {
    *d++ = *s++;
  }

  return dest;
}

void* memmove(void* dest, const void* src, size_t count) {
  unsigned char* d = (unsigned char*)dest;
  const unsigned char* s = (const unsigned char*)src;

  if(d == s || count == 0) {
    return dest;
  }

  if(d < s) {
    return memcpy(dest, src, count);
  }

  d += count;
  s += count;
  while(count-- > 0) {
    *--d = *--s;
  }

  return dest;
}

int memcmp(const void* lhs, const void* rhs, size_t count) {
  const unsigned char* a = (const unsigned char*)lhs;
  const unsigned char* b = (const unsigned char*)rhs;

  while(count-- > 0) {
    if(*a != *b) {
      return (int)(*a - *b);
    }
    a++;
    b++;
  }

  return 0;
}

void* memchr(const void* ptr, int value, size_t count) {
  const unsigned char* p = (const unsigned char*)ptr;
  unsigned char target = (unsigned char)value;

  while(count-- > 0) {
    if(*p == target) {
      return (void*)p;
    }
    p++;
  }

  return NULL;
}

int ffs(int value) {
  unsigned int v = (unsigned int)value;
  if(v == 0) {
    return 0;
  }

  int index = 1;
  while((v & 1u) == 0u) {
    v >>= 1;
    index++;
  }

  return index;
}

// Decode one scalar without inspecting bytes beyond it or the supplied span.
int utf8_decode_n(const char* s, size_t len, uint32_t* scalar, size_t* used) {
  if(!s || !scalar || !used) { return -1; }
  *used = 0;
  if(!len) { return -2; }
  unsigned lead = (unsigned char)s[0], width;
  uint32_t value;
  if(lead < 0x80) { width = 1; value = lead; }
  else if(lead >= 0xc2 && lead <= 0xdf) { width = 2; value = lead & 31; }
  else if(lead >= 0xe0 && lead <= 0xef) { width = 3; value = lead & 15; }
  else if(lead >= 0xf0 && lead <= 0xf4) { width = 4; value = lead & 7; }
  else { return -1; }

  for(unsigned i = 1; i < width; ++i) {
    if(i == len) { return -2; }
    unsigned b = (unsigned char)s[i];
    if(b < 0x80 || b > 0xbf) { return -1; }
    if(i == 1 && ((lead == 0xe0 && b < 0xa0) || (lead == 0xed && b >= 0xa0) ||
                  (lead == 0xf0 && b < 0x90) || (lead == 0xf4 && b >= 0x90))) { return -1; }
    value = (value << 6) | (b & 63);
  }
  *scalar = value;
  *used = width;
  return 0;
}

int utf8_decode(const char* s, uint32_t* scalar, size_t* used) {
  return utf8_decode_n(s, 4, scalar, used);
}

size_t utf8_encode(uint32_t scalar, char* out) {
  if(!out || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) { return 0; }
  if(scalar < 0x80) { out[0] = (char)scalar; return 1; }
  unsigned width = scalar < 0x800 ? 2 : scalar < 0x10000 ? 3 : 4;
  for(unsigned i = width - 1; i; --i) {
    out[i] = (char)(0x80 | (scalar & 63));
    scalar >>= 6;
  }
  static const unsigned char leads[] = {0, 0, 0xc0, 0xe0, 0xf0};
  out[0] = (char)(leads[width] | scalar);
  return width;
}

bool utf8_validate(const char* s, size_t len) {
  while(len) {
    uint32_t scalar;
    size_t used;
    if(utf8_decode_n(s, len, &scalar, &used)) { return false; }
    s += used;
    len -= used;
  }
  return true;
}

size_t utf8_strlen(const char* s) {
  size_t count = 0;
  if(!s) { return (size_t)-1; }
  while(*s) {
    uint32_t scalar;
    size_t used;
    if(utf8_decode(s, &scalar, &used)) { return (size_t)-1; }
    s += used;
    ++count;
  }
  return count;
}
