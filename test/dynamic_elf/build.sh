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
for lib in leaf left right; do
  printf '.text\n.globl %s\n%s: ret\n.section .note.GNU-stack,"",@progbits\n' "$lib" "$lib" | as --64 -o "$out/$lib.o"
done
ld -shared --hash-style=sysv -soname libldleaf.so -o "$out/libldleaf.so" "$out/leaf.o"
for lib in left right; do
  ld -shared --hash-style=sysv -soname "libld$lib.so" -o "$out/libld$lib.so" "$out/$lib.o" --no-as-needed "$out/libldleaf.so"
done
ld -pie --hash-style=sysv --no-dynamic-linker -e _start -o "$out/graph" "$out/simple.o" --no-as-needed "$out/libldleft.so" "$out/libldright.so" -rpath-link "$out"
for unit in symbols imports reloc_main; do
  cc -Iinclude -fPIC -ffreestanding -fno-stack-protector -mno-red-zone -c "test/dynamic_elf/$unit.c" -o "$out/$unit.o"
done
ld -shared -z now --hash-style=sysv -soname libldsymbols.so -o "$out/libldsymbols.so" "$out/symbols.o"
ld -shared -z now --hash-style=sysv -soname libldimports.so -o "$out/libldimports.so" "$out/imports.o" "$out/libldsymbols.so"
for kind in fixed pie; do
  flags=-pie
  if test "$kind" = fixed; then flags=; fi
  ld $flags -E -z now --hash-style=sysv --dynamic-linker /lib/ld-menios-x86-64.so.1 -e _start -o "$out/reloc-$kind" "$out/reloc_main.o" "$out/libldimports.so" -rpath-link "$out"
done
