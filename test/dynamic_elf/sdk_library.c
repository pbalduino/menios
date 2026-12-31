#include <errno.h>
#include <stdlib.h>
__thread int library_value = VERSION;
static int initialized;
__attribute__((constructor)) static void init(void) { initialized = getenv("PATH") != NULL; }
int sdk_version(void) {
  errno = ERANGE;
  return initialized ? library_value++ : -1;
}
