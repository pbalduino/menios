#include "internal.h"
#include <dlfcn.h>
#include <signal.h>

// All graph mutations take gate. User callbacks run outside it. During a
// callback its thread may re-enter; competing operations report busy.
static unsigned gate, callback_owner, callback_depth;
static uintptr_t next_handle = 1;
static void* recovery[5];
static char* recovery_error;

static unsigned thread(void) {
#ifdef MENIOS_LOADER_TEST
  return 1;
#else
  return (unsigned)__menios_syscall0(SYS_THREAD_SELF);
#endif
}

#ifndef MENIOS_LOADER_TEST
static sigset_t saved_mask;
#endif
static void lock(void) {
#ifndef MENIOS_LOADER_TEST
  // A signal handler can enter its first PLT call on the interrupted thread.
  sigset_t all=~(sigset_t)0, previous=0;
  __menios_syscall3(SYS_SIGPROCMASK,SIG_BLOCK,(long)&all,(long)&previous);
#endif
  while(__atomic_exchange_n(&gate,1,__ATOMIC_ACQUIRE)) { __menios_syscall0(SYS_YIELD); }
#ifndef MENIOS_LOADER_TEST
  saved_mask=previous;
#endif
}
static void unlock(void) {
#ifndef MENIOS_LOADER_TEST
  sigset_t previous=saved_mask;
#endif
  __atomic_store_n(&gate,0,__ATOMIC_RELEASE);
#ifndef MENIOS_LOADER_TEST
  __menios_syscall3(SYS_SIGPROCMASK,SIG_SETMASK,(long)&previous,0);
#endif
}

static void message(char* out, const char* first, const char* second) {
  size_t used = 0;
  const char* parts[] = {first, second ? ": " : "", second ? second : ""};
  for(unsigned i=0;i<3;++i) {
    for(const char* s=parts[i]; *s && used+1<MENIOS_DL_ERROR; ++s) { out[used++] = *s; }
  }
  out[used] = 0;
}

void ld_recover(const ld_object_t* o, const char* reason) {
  if(recovery_error) {
    message(recovery_error,o->path,reason);
    __builtin_longjmp(recovery,1);
  }
}

static bool enter(char* error) {
  lock();
  if(callback_depth && callback_owner != thread()) {
    message(error,"library lifecycle callback in progress",NULL);
    unlock();
    return false;
  }
  return true;
}

static void begin_callbacks(void) {
  callback_owner = thread();
  ++callback_depth;
  unlock();
}

void ld_lifecycle_enter(void) {
  for(;;) {
    lock();
    if(!callback_depth || callback_owner == thread()) { break; }
    unlock();
    __menios_syscall0(SYS_YIELD);
  }
  begin_callbacks();
}

void ld_lifecycle_leave(void) {
  lock();
  --callback_depth;
  unlock();
}

static uint32_t closure(uint32_t roots, bool bindings) {
  uint32_t previous;
  do {
    previous = roots;
    for(unsigned i=0; i<object_count; ++i) {
      if(!(roots & LD_BIT(i))) { continue; }
      ld_object_t* o = objects+i;
      if(bindings) { roots |= o->suppliers; if(o->lazy) { roots |= o->local_scope; } }
      for(size_t j=0; j<o->ndep; ++j) { roots |= LD_BIT(o->deps[j]); }
    }
  } while(previous != roots);
  return roots;
}

static unsigned compact(unsigned* list, unsigned count, uint32_t remove) {
  unsigned saved = 0;
  for(unsigned i=0; i<count; ++i) {
    if(!(remove & LD_BIT(list[i]))) { list[saved++] = list[i]; }
  }
  return saved;
}

static void release_objects(uint32_t remove) {
  for(unsigned i=1; i<object_count; ++i) {
    if(!(remove & LD_BIT(i))) { continue; }
    ld_object_t* o = objects+i;
    if(o->resolved_plt) { __menios_syscall2(SYS_MUNMAP,(long)o->resolved_plt,o->plt_count*sizeof(uintptr_t)); }
    if(o->span) { __menios_syscall2(SYS_MUNMAP,o->base,o->span); }
    memset(o,0,sizeof(*o));
  }
  order_count = compact(order,order_count,remove);
  discovery_count = compact(discovery,discovery_count,remove);
  while(object_count > 1 && !objects[object_count-1].path[0]) { --object_count; }
}

static void* open_object(const char* name, int flags, char* error) {
  if(!enter(error)) { return NULL; }
  int binding = flags & (RTLD_NOW|RTLD_LAZY);
  if((flags & ~(RTLD_NOW|RTLD_LAZY|RTLD_GLOBAL)) || (binding != RTLD_NOW && binding != RTLD_LAZY) || ld_finishing()) {
    message(error,"invalid flags or process finalizing",NULL); unlock(); return NULL;
  }
  if(__builtin_setjmp(recovery)) {
    recovery_error = NULL;
    ld_drop_io();
    release_objects(ld_staged);
    ld_staged = 0;
    unlock();
    return NULL;
  }
  recovery_error = error;
  unsigned first = discovery_count;
  unsigned root = name ? ld_load(objects,name,true) : 0;
  for(unsigned k=first; k<discovery_count; ++k) {
    ld_object_t* o = objects+discovery[k];
    for(unsigned j=0; j<o->ndep; ++j) { o->deps[j]=ld_load(o,ld_string(o,o->needed[j]),false); }
  }
  uint32_t scope = closure(LD_BIT(root),false);
  if(name && callback_depth) {
    uint32_t existing = scope & ~ld_staged;
    for(unsigned i=1; i<object_count; ++i) {
      if((existing & LD_BIT(i)) && !ld_initialized(i)) { ld_fail(objects+i,"initialization pending"); }
    }
  }
  unsigned generation = ld_runtime.generation;
  for(unsigned k=first; k<discovery_count; ++k) {
    ld_object_t* o = objects+discovery[k];
    o->local_scope = scope;
    o->lazy = binding==RTLD_LAZY && !ld_force_eager;
    ld_tls_plan(o,false,NULL,NULL,&generation);
    if(o->tags[DT_FLAGS] & 16) { ld_fail(o,"late initial-exec TLS"); }
  }
  ld_visit(root);
  ld_relocate_set(ld_staged);
  ld_collect_hooks(ld_staged);
  if(!objects[root].references && !next_handle) { ld_fail(objects+root,"handle space exhausted"); }
  if(objects[root].references==UINT32_MAX) { ld_fail(objects+root,"handle reference limit"); }
  if(binding==RTLD_NOW) { ld_force_now(scope & ~ld_staged); }
  ld_tls_publish(ld_staged,generation);
  unsigned callbacks[LD_OBJECTS], count=0;
  for(unsigned k=0; k<order_count; ++k) {
    unsigned i=order[k];
    if((flags & RTLD_GLOBAL) && (scope & LD_BIT(i))) { objects[i].global=true; }
    if(ld_staged & LD_BIT(i)) {
      callbacks[count++]=i;
      if(objects[i].tls_id) { objects[i].pinned=true; }
    }
  }
  recovery_error = NULL;
  ld_staged = 0;
  ld_object_t* object = objects+root;
  if(!object->references++) { object->handle = next_handle++; }
  void* handle = (void*)object->handle;
  if(!count) { unlock(); return handle; }
  begin_callbacks();
  for(unsigned k=0; k<count; ++k) { ld_init_one(callbacks[k]); }
  ld_lifecycle_leave();
  error[0]=0;
  return handle;
}

static ld_object_t* get_handle(void* handle, char* error) {
  for(unsigned i=0; i<object_count; ++i) {
    if(objects[i].references && objects[i].handle == (uintptr_t)handle) { return objects+i; }
  }
  message(error,"invalid or closed library handle",NULL);
  return NULL;
}

static void* lookup(void* handle, const char* name, char* error,
                    void* (*tls)(const struct menios_tls_index*)) {
  if(!enter(error)) { return NULL; }
  ld_object_t* root = get_handle(handle,error);
  if(!root || !name || !*name) {
    if(root) { message(error,"empty symbol name",NULL); }
    unlock(); return NULL;
  }
  if(__builtin_setjmp(recovery)) { recovery_error=NULL; unlock(); return NULL; }
  recovery_error=error;
  unsigned queue[LD_OBJECTS], count=1;
  queue[0] = root-objects;
  uint32_t queued = LD_BIT(queue[0]);
  if(root==objects) {
    count=0;
    for(unsigned i=0; i<discovery_count; ++i) {
      unsigned j=discovery[i];
      if(objects[j].global && !objects[j].unloading) { queue[count++]=j; }
    }
  }
  for(unsigned k=0; k<count; ++k) {
    ld_object_t* o = objects+queue[k];
    const ld_symbol_t* sym = ld_find_symbol(o,name);
    if(sym) {
      if((sym->info & 15)==6) {
        if(!o->tls_id || sym->value >= o->tls.size || sym->size > o->tls.size-sym->value) {
          ld_fail(o,"invalid TLS definition");
        }
        struct menios_tls_index index = {o->tls_id,sym->value};
        recovery_error=NULL; unlock(); return tls(&index);
      }
      uintptr_t result=ld_symbol_value(o,sym);
      recovery_error=NULL; unlock(); return (void*)result;
    }
    if(root==objects) { continue; }
    for(unsigned j=0; j<o->ndep; ++j) {
      unsigned dep=o->deps[j];
      if(!(queued & LD_BIT(dep))) { queued|=LD_BIT(dep); queue[count++]=dep; }
    }
  }
  message(error,"missing symbol",name);
  recovery_error=NULL; unlock(); return NULL;
}

static int close_object(void* handle, char* error) {
  if(!enter(error)) { return -1; }
  ld_object_t* o = get_handle(handle,error);
  if(!o) { unlock(); return -1; }
  if(callback_depth || ld_finishing()) {
    message(error,"close during lifecycle callback",NULL); unlock(); return -1;
  }
  --o->references;
  uint32_t keep=0, live=0;
  for(unsigned i=0; i<object_count; ++i) {
    if(objects[i].pinned || objects[i].references) { keep |= LD_BIT(i); }
    if(objects[i].path[0]) { live |= LD_BIT(i); }
  }
  uint32_t remove = live & ~closure(keep,true);
  unsigned callbacks[LD_OBJECTS], count=0;
  for(unsigned k=order_count; k; --k) {
    unsigned i=order[k-1];
    if(remove & LD_BIT(i)) { callbacks[count++]=i; objects[i].unloading=true; }
  }
  if(!count) { unlock(); return 0; }
  begin_callbacks();
  for(unsigned k=0; k<count; ++k) { ld_fini_one(callbacks[k]); }
  lock();
  --callback_depth;
  release_objects(remove);
  unlock();
  error[0]=0;
  return 0;
}

static long fork_process(void) {
  char error[MENIOS_DL_ERROR];
  if(!enter(error)) { return -EBUSY; }
  long result = __menios_syscall0(SYS_FORK);
  if(!result && callback_depth) { callback_owner=thread(); }
  unlock();
  return result;
}

void ld_loader_api(void) {
  ld_runtime.open=open_object;
  ld_runtime.symbol=lookup;
  ld_runtime.close=close_object;
  ld_runtime.fork_process=fork_process;
}

uintptr_t ld_plt_bind(ld_object_t* candidate, size_t slot) {
  lock();
  for(unsigned i=0; i<object_count; ++i) {
    ld_object_t* o = objects+i;
    if(o==candidate && o->path[0] && o->lazy) {
      uintptr_t value = ld_resolve_slot(o,slot,true);
      unlock();
      return value;
    }
  }
  ld_fail(objects,"invalid PLT owner");
}
