# Userland SDK and static executables

`make sdk` stages the toolchain under `build/sdk`. Application code includes
the exported headers and implements `main`. The compiler wrapper supplies the
startup object, libraries and linker script. For example, from the repository
root, build an existing utility with:

```sh
make sdk
build/sdk/bin/menios-gcc app/echo/echo.c -o /tmp/echo.elf
readelf -lW /tmp/echo.elf
```

| SDK path | Purpose |
| --- | --- |
| `include/` | C library and meniOS ABI headers |
| `lib/crt0.o` | Entry, libc initialization, call to main and process exit |
| `lib/libmeniosc.a` | C runtime and syscall wrappers |
| `lib/user_elf.ld` | Static ELF layout shared with the kernel |
| `bin/menios-gcc` | Selects the compiler and supplies the freestanding compile and link flags |
| `bin/menios-ar`, `bin/menios-ranlib` | Archive tools for SDK libraries |

The build preprocesses `linker/user_elf.ld.S` with `include/kernel/vm_layout.h`.
New binaries have separate executable, read-only and writable load segments.
The linker also emits the TLS initialization image for the runtime. Older
compact SDK binaries remain loadable. See the [ELF loader](../architecture/elf_loader.md)
and the [address windows](../architecture/per_process_vm.md#address-windows).

`user/crt/crt0.S` preserves argc, argv and envp across libc initialization.
The runtime initializes the main pthread and environment, calls main, flushes
streams, runs registered exit functions and exits with the program's return
code. The pthread runtime gives each worker its own thread-local objects and
errno. See the [userspace pthread guide](../userspace/pthreads.md).

`make build` stages the in-tree programs and builds the boot image.
`make vm-check-payload` links the guest regression executable with the SDK.
`make check-vm` exercises it under QEMU. The shared syscall numbers are in
`include/menios/syscall.h`. The [ABI reference](../architecture/syscall_abi.md)
describes calling conventions and supported operations.
