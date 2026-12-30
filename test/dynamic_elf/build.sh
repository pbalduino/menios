#!/bin/sh
set -eu
out=${1:-build/test/dynamic-elf}
mkdir -p "$out"
cc -Iinclude -ffreestanding -fPIC -fvisibility=hidden -fno-stack-protector -mno-red-zone -c test/dynamic_elf/inspect.c -o "$out/inspect.o"
cc -c test/dynamic_elf/inspect.S -o "$out/start.o"
ld -shared -Bsymbolic -e _start -o "$out/inspect.so" "$out/start.o" "$out/inspect.o"
as --64 test/dynamic_elf/simple.S -o "$out/simple.o"
ld -e _start -o "$out/fixed" "$out/simple.o"
ld -pie --no-dynamic-linker -e _start -o "$out/pie" "$out/simple.o"
