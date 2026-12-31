# Native ELF interpreter

The image installs a freestanding x86-64 ET_DYN interpreter at
`/lib/ld-menios-x86-64.so.1`. Kernel exec maps the main program and this
interpreter. The latter uses system calls directly, has no shared library
dependencies or bootstrap relocations, and reads ELF program headers and
PT_DYNAMIC. Strip section or debug information freely.

Dependencies must have a simple DT_NEEDED filename. Search uses LD_LIBRARY_PATH,
then the requesting object's DT_RUNPATH, then /lib and /usr/lib. Search
components must be normalized absolute directories. The loader ignores the
environment path in secure execution. Relative paths, $ORIGIN, and DT_RPATH
are outside the initial profile. A library file must have execute permission.

The loader discovers a single namespace breadth-first in NEEDED order. It
deduplicates normalized paths and device/inode identities. A VFS mount
has a stable nonzero device number for its lifetime, so ext2 hard links
resolve to the same object even through different search directories. Conflicting SONAMEs
and cycles fail before entry. Limits per process are 32 objects, 32 direct
dependencies per object, 128 program headers per object and 255 path bytes.
On startup failure the loader reports the object and reason on stderr and exits 127.
The kernel reclaims outstanding resources at exit.

Build with the normal image target. Run
`make dynamic-elf-check-payload` to build the target fixtures and
`make test-dynamic-elf` to exercise malformed metadata and graph order.
Use `scripts/qemu_iso_validation.py --elf-graph` for the packaged interpreter
and `--elf-entry` in a separate run for the kernel startup ABI.

## Eager AMD64 binding

Use PIC and the SysV hash table (`--hash-style=sysv` or `both`). The
interpreter bounds symbol counts and hash chains using DT_HASH. All referenced
symbol, string and RELA tables must be in read-only loads. It accepts
R_X86_64_RELATIVE (B+A), R_X86_64_64 (S+A), GLOB_DAT and JUMP_SLOT (S).
Targets must be aligned 64-bit slots in writable, non-executable loads.
Binding completes before page-aligned RELRO protection or application entry.

Lookup begins in the main program, followed by the breadth-first NEEDED
scope. The first visible global or weak definition wins. Local and nondefault
visibility references bind inside their defining object. Unresolved weak
imports resolve to zero. Unresolved strong imports, text relocations, COPY,
IFUNC, packed relocations, GNU symbol versions and TLSDESC cause a load error.
The interpreter exports no application symbols. Run the guest relocation
fixtures with `scripts/qemu_iso_validation.py --elf-reloc`.

## Startup and termination

The kernel transfers to the interpreter with a 16-byte aligned stack. After
eager relocation, RELRO and validation of every callback, the interpreter
jumps to the main entry with the original stack. RDX and RCX carry the
initialize and finalize functions respectively. R8 points to the process loader registry. The SDK's `crt0-dynamic.o`
decodes argc/argv/envp from that stack. Its libc entry establishes the main
thread context and environment, records the one process-wide finalizer, and
then calls initialize. Dynamic PIEs and their libraries share a single libc,
allocator, pthread implementation, environment and exit registry.

The main preinit array runs first. In dependency-first order, each module
runs DT_INIT then its init array in forward order. Normal exit runs atexit
callbacks, then finalizes completed modules in reverse order (main first).
Within a module the fini array runs backward before DT_FINI. Libc flushes
streams and releases the environment afterward. The loader snapshots up to
128 entries per array, each pointing into executable code owned by the module.
Cycles, DSO preinit, invalid sizes and invalid callbacks fail before entry.

Initialization and finalization each have a single owner. Re-entry into the
same phase returns without repeating a callback. Exit during initialization
finalizes only completed modules. Fork copies this state. Exec replaces the
graph without finalizing it. Immediate exit and fatal termination bypass
callbacks. Worker pthread_exit retires the thread; if the last thread uses
pthread_exit, kernel termination bypasses normal process finalization.

Run the production-CRT and SDK-libc lifecycle regression with
`scripts/qemu_iso_validation.py --elf-hooks --elf-lifecycle`.

## Building a program or a plugin

Run these commands on the Linux SDK build host (the project Docker image on
macOS). The library built here can be replaced between launches by another
implementation with the same calling convention, exported names and layouts.

```sh
make sdk
cc=build/sdk/bin/menios-gcc
"$cc" -shared -DVERSION=2 -Wl,-soname,libfixture.so.1 test/dynamic_elf/sdk_library.c -o /tmp/libfixture.so.1
MENIOS_LINK_MODE=dynamic MENIOS_ENABLE_SSE=1 "$cc" test/dynamic_elf/sdk_main.c -L/tmp -l:libfixture.so.1 -lm -lpthread -o /tmp/sdk-main
readelf -lWd /tmp/sdk-main
readelf -dWr /tmp/libfixture.so.1
nm -D --defined-only /tmp/libfixture.so.1
```

Install the executable under `/bin` and the executable library file under
`/lib/libfixture.so.1`. The image already installs the interpreter,
`libmeniosc.so.1` and `libm.so.1`. Runtime filenames match their SONAMEs
on both ext2 and FAT images. Dynamic mode searches the scripts in `lib/shared` for `-lc`,
`-lm`, `-lpthread` and `-ldl`. Pthreads and the dl API live in libc.
The loader and libc use a private handoff and ship together. Keep exported
function signatures, public structure layouts, data sizes and TLS contracts
compatible within one SONAME. Change the major filename for an incompatible
ABI. Native TCC applications currently use the static SDK profile.

## Thread-local storage

Each PT_TLS module has a one-based ID. The interpreter publishes validated
templates after relocation. The initial graph reserves aligned blocks below
the thread pointer, with the main module nearest to it. FS:0 holds the
pthread context and the dynamic thread vector follows that context. For
each worker, libc copies initialized bytes and clears TLS BSS before its
start routine. Fork inherits the calling thread's values. Exec builds a fresh
registry. The aggregate startup allocation is bounded at 32 MiB and module
alignment at 4096 bytes.

The SDK supports GNU general-dynamic and local-dynamic via
`__tls_get_addr`, startup initial-exec, and local-exec for the main image.
The ELF relocations are DTPMOD64, DTPOFF64 and TPOFF64. A late module
uses general/local-dynamic. Each thread allocates its late block on first
access, using the published generation and immutable module ID. An allocation
failure during TLS access terminates the process with status 127. Thread
exit releases late blocks after pthread-key destructors. Once published, a
TLS-bearing DSO and its dependencies stay resident until process teardown.
A failed load publishes no TLS IDs.

## Runtime loading

Include `<dlfcn.h>`. For example, a dynamic executable can load a local
plugin and check a data symbol with the following code.

```c
void *h = dlopen("plugin.so", RTLD_NOW | RTLD_LOCAL);
if (!h) { fprintf(stderr, "%s\n", dlerror()); return 1; }
int *state = dlsym(h, "plugin_state");
char *error = dlerror();
if (error) { fprintf(stderr, "%s\n", error); dlclose(h); return 1; }
printf("%d\n", *state);
return dlclose(h) != 0;
```

A bare name uses the target library search path. An absolute normalized path
selects that file directly. Loading a dependency graph is transactional through
relocation, RELRO and hook validation. Constructors run before the handle is
returned. Each successful open owns a reference. A handle searches its object,
then its dependencies breadth-first. `RTLD_GLOBAL` promotes that graph into
process-wide lookup. `dlopen(NULL, RTLD_NOW)` obtains a handle on this
global scope. `dlerror()` reports and consumes the calling thread's diagnostic,
including the distinction between a missing symbol and a symbol valued zero.
Statically linked binaries report an unavailable loader through the same API.

Stop calls into a plugin, release callbacks and join plugin-owned threads
before the last close. The loader retains startup modules, TLS modules,
reachable dependencies and libraries supplying live relocations. It runs
finalizers and releases mappings for unreachable objects. A stale handle is
rejected, and reopening an unloaded object initializes a new instance.
Successful operations clear previous diagnostics on their calling thread.
The loader serializes graph updates and releases its lock before calling
user code. A constructor may open and query another library whose existing dependencies have completed initialization. Reopening an object while its own constructor is running reports a pending initialization. Competing
threads receive a busy diagnostic during a callback, and close is deferred
by the caller during lifecycle callbacks. Fork from a competing thread can
return EBUSY during this interval. The public profile is a single namespace.

## Optional lazy PLT binding

Startup and SDK links default to eager resolution. To defer binding for a
runtime plugin, build it with `MENIOS_BINDING=lazy menios-gcc -shared`
and open it with `RTLD_LAZY`. Data relocations still bind at load time.
NOW flags in the library, `RTLD_NOW`, a nonempty startup `LD_BIND_NOW`, or
secure execution select eager binding. Opening an existing lazy dependency
with NOW validates and binds its remaining PLT slots.

The AMD64 GNU PLT trampoline preserves SysV integer and SSE arguments,
variadic AL, stack arguments and alignment. It resolves only a validated
JUMP_SLOT in that object's GOT. The first call records the target under the
loader lock. The runtime retains its defining library. An unresolved function
at first call terminates the process with a diagnostic and status 127.
The lazy profile keeps its PLT slots writable outside RELRO, with text RX.
The eager SDK profile seals the entire GOT. The supported compiler ABI
uses baseline x86-64 and SSE2 for floating-point arguments.

## Guest regression and measurements

Build the payload with `make dynamic-elf-check-payload elf-lifecycle-check-payload`.
Run `python3 scripts/qemu_iso_validation.py --elf-sdk --elf-hooks --elf-reloc --elf-graph --elf-lifecycle --timeout 240`
against a built image. The fixtures cover shared-library replacement, TLS
across thread creation and fork, rollback, close/reopen, lazy resolution and
independent processes sharing physical frames. The runner prints frame counts
and timings for plugin load, first call and 1000 subsequent calls.

One two-vCPU QEMU run measured 4.226 ms to open the lazy fixture and
0.379 ms for its first call, versus 3.407 ms and 0.071 ms with eager binding.
The 1000-call loops took 0.305 ms and 0.282 ms respectively. These are
single-run guest clock observations, sensitive to scheduling and emulation.
The page-sharing workload saved 35 frames (140 KiB compared with one frame
per mapping) when the second process loaded the fixture. The last close
released its 32 tested RX and read-only data frames.
