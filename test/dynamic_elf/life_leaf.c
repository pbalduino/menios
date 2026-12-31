extern void record(char);
extern void publish(void);
__thread int leaf_value = 17;
static __thread unsigned char leaf_zero[5] __attribute__((aligned(64)));
int leaf_tls(int old, int next) {
  if(leaf_value != old || leaf_zero[2] != old-17 || ((unsigned long)leaf_zero & 63)) { return 0; }
  leaf_value = next;
  leaf_zero[2] = next-17;
  return 1;
}
void leaf_init(void) { record(leaf_tls(17,18) ? 'L' : '!'); }
__attribute__((constructor(101))) static void first(void) { record('1'); }
__attribute__((constructor(102))) static void second(void) { record('2'); }
__attribute__((destructor(101))) static void fini_first(void) { record('a'); }
__attribute__((destructor(102))) static void fini_second(void) { record('b'); }
void leaf_fini(void) { record('l'); publish(); }
