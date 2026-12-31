static __thread volatile int branch_tls __attribute__((tls_model("initial-exec"))) = BRANCH;
extern void record(char);
__attribute__((constructor)) static void initialize(void) { record(branch_tls == BRANCH ? BRANCH : '!'); ++branch_tls; }
__attribute__((destructor)) static void finalize(void) { record(BRANCH + ('a'-'A')); }
