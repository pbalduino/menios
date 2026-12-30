extern void record(char);
extern void publish(void);
void leaf_init(void) { record('L'); }
__attribute__((constructor(101))) static void first(void) { record('1'); }
__attribute__((constructor(102))) static void second(void) { record('2'); }
__attribute__((destructor(101))) static void fini_first(void) { record('a'); }
__attribute__((destructor(102))) static void fini_second(void) { record('b'); }
void leaf_fini(void) { record('l'); publish(); }
