// This member is extracted by the reference to archive_value in main.
#include <unistd.h>
int archive_value(void) { return 101; }
__attribute__((constructor(101))) static void start(void) { write(1, "A", 1); }
__attribute__((destructor(101))) static void finish(void) { write(1, "a", 1); }
