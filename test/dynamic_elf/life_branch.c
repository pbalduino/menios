extern void record(char);
__attribute__((constructor)) static void initialize(void) { record(BRANCH); }
__attribute__((destructor)) static void finalize(void) { record(BRANCH + ('a'-'A')); }
