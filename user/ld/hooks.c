#include "internal.h"

typedef void (*hook_fn)(void);
enum { MAX_HOOKS = 128 };
typedef struct {
  size_t count;
  hook_fn items[MAX_HOOKS];
} hook_array_t;

static hook_array_t preinit;
static struct {
  hook_fn init, fini;
  hook_array_t init_array, fini_array;
  bool completed;
} hooks[LD_OBJECTS];
static bool started, finishing;

static hook_fn executable(ld_object_t* o, uintptr_t va) {
  hook_fn f = (hook_fn)ld_range(o, va, 1, PF_X);
  if(!f) { ld_fail(o, "invalid lifecycle function"); }
  return f;
}

static void collect(ld_object_t* o, unsigned array, unsigned size, hook_array_t* out) {
  bool present = (o->seen & (1ull<<array)) != 0;
  if(present != ((o->seen & (1ull<<size)) != 0)) { ld_fail(o, "incomplete lifecycle array"); }
  size_t bytes = o->tags[size];
  if(!bytes) { return; }
  if(bytes % sizeof(uintptr_t) || o->tags[array]%sizeof(uintptr_t) || bytes/sizeof(uintptr_t)>MAX_HOOKS) {
    ld_fail(o, "invalid lifecycle array size");
  }
  const uintptr_t* entries = ld_range(o, o->tags[array], bytes, PF_R);
  if(!entries) { ld_fail(o, "invalid lifecycle array"); }
  out->count = bytes/sizeof(*entries);
  for(size_t i=0; i<out->count; ++i) { out->items[i] = executable(o, entries[i]-o->bias); }
}

// Validate and snapshot all callbacks before handing control to the runtime.
void ld_collect_hooks(uint32_t mask) {
  for(size_t i=0; i<object_count; ++i) {
    if(!(mask & LD_BIT(i))) { continue; }
    memset(hooks+i,0,sizeof(hooks[i]));
    ld_object_t* o = &objects[i];
    if(i && (o->seen & ((1ull<<DT_PREINIT_ARRAY)|(1ull<<DT_PREINIT_ARRAYSZ)))) {
      ld_fail(o, "preinit in shared library");
    }
    if(!i) { collect(o, DT_PREINIT_ARRAY, DT_PREINIT_ARRAYSZ, &preinit); }
    if(o->seen & (1ull<<DT_INIT)) { hooks[i].init = executable(o, o->tags[DT_INIT]); }
    if(o->seen & (1ull<<DT_FINI)) { hooks[i].fini = executable(o, o->tags[DT_FINI]); }
    collect(o, DT_INIT_ARRAY, DT_INIT_ARRAYSZ, &hooks[i].init_array);
    collect(o, DT_FINI_ARRAY, DT_FINI_ARRAYSZ, &hooks[i].fini_array);
  }
}

void ld_prepare_hooks(void) { ld_collect_hooks(UINT32_MAX); }

bool ld_initialized(unsigned i) { return hooks[i].completed; }

void ld_init_one(unsigned i) {
  if(finishing || hooks[i].completed) { return; }
  if(hooks[i].init) { hooks[i].init(); }
  for(size_t j=0; j<hooks[i].init_array.count; ++j) { hooks[i].init_array.items[j](); }
  hooks[i].completed = true;
}

void ld_fini_one(unsigned i) {
  if(!hooks[i].completed) { return; }
  hooks[i].completed = false;
  for(size_t j=hooks[i].fini_array.count; j; --j) { hooks[i].fini_array.items[j-1](); }
  if(hooks[i].fini) { hooks[i].fini(); }
}

void ld_initialize(void) {
  ld_lifecycle_enter();
  if(!started) {
    started = true;
    unsigned count = order_count;
    for(size_t j=0; j<preinit.count; ++j) { preinit.items[j](); }
    for(unsigned k=0; k<count; ++k) { ld_init_one(order[k]); }
  }
  ld_lifecycle_leave();
}

bool ld_finishing(void) { return finishing; }

void ld_finalize(void) {
  ld_lifecycle_enter();
  if(!finishing) {
    finishing = true;
    for(unsigned k=order_count; k; --k) { ld_fini_one(order[k-1]); }
  }
  ld_lifecycle_leave();
}
