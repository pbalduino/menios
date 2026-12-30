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
On failure the loader reports the object and reason on stderr and exits 127.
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
IFUNC, packed relocations, GNU symbol versions and TLS cause startup failure.
The interpreter exports no application symbols. Run the guest relocation
fixtures with `scripts/qemu_iso_validation.py --elf-reloc`.

## Startup and termination

The kernel transfers to the interpreter with a 16-byte aligned stack. After
eager relocation, RELRO and validation of every callback, the interpreter
jumps to the main entry with the original stack. RDX and RCX carry the
initialize and finalize functions respectively. The SDK's `crt0-dynamic.o`
decodes argc/argv/envp from that stack. Its libc entry establishes the main
thread context and environment, records the one process-wide finalizer, and
then calls initialize. Compile TLS-free PIC DSOs against this ABI. The guest
fixture links one SDK libc into the main ET_EXEC. Shared libc and per-module
TLS are tracked in #497 and #496.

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
