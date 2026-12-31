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
for lib in leaf left right diamond; do
  printf '.text\n.globl %s\n%s: ret\n.section .note.GNU-stack,"",@progbits\n' "$lib" "$lib" | as --64 -o "$out/$lib.o"
done
ld -shared --hash-style=sysv -soname libldleaf.so -o "$out/libldleaf.so" "$out/leaf.o"
for lib in left right; do
  set --
  if test "$lib" = right; then set -- -rpath /usr/lib; fi
  ld "$@" -shared --hash-style=sysv -soname "libld$lib.so" -o "$out/libld$lib.so" "$out/$lib.o" --no-as-needed "$out/libldleaf.so"
done
ld -shared --hash-style=sysv -soname diamond.so -o "$out/diamond.so" "$out/diamond.o" --no-as-needed "$out/libldleft.so" "$out/libldright.so"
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
target=build/sdk/bin/menios-gcc
"$target" test/dynamic_elf/life_driver.c -o "$out/life_driver"
for unit in life_main life_leaf late_tls; do
  "$target" -fPIC -c "test/dynamic_elf/$unit.c" -o "$out/$unit.o"
done
ld -shared --hash-style=sysv -z now -init leaf_init -fini leaf_fini -soname libldbase.so -o "$out/libldbase.so" "$out/life_leaf.o"
for branch in B D; do
  "$target" -fPIC "-DBRANCH='$branch'" -c test/dynamic_elf/life_branch.c -o "$out/branch$branch.o"
  ld -shared --hash-style=sysv -z now -soname "libld$branch.so" -o "$out/libld$branch.so" "$out/branch$branch.o" --no-as-needed "$out/libldbase.so"
done
cc -nostdlib -no-pie -Wl,-T,test/dynamic_elf/life.ld -Wl,-E,-z,now,--hash-style=sysv,--dynamic-linker,/lib/ld-menios-x86-64.so.1 -o "$out/life_main" build/sdk/lib/crt0-dynamic.o "$out/life_main.o" "$out/late_tls.o" -Wl,--wrap=__menios_init_dynamic_libc -Wl,--no-as-needed "$out/libldB.so" "$out/libldD.so" "$out/libldbase.so" -Wl,-rpath-link,"$out" build/sdk/lib/libmeniosc.a -lgcc
# Preserve runtime program headers and dynamic tables; the loader must work
# even when the ELF header advertises no section-header table at all.
strip --strip-all "$out/graph" "$out/libldleaf.so"
python3 - "$out/graph" "$out/libldleaf.so" <<'PY'
import sys
for filename in sys.argv[1:]:
    with open(filename, 'r+b') as stream:
        stream.seek(40)
        stream.write(bytes(8))
        stream.seek(58)
        stream.write(bytes(6))
PY

"$target" test/dynamic_elf/negative.c -o "$out/negative"
python3 - "$out" <<'PYFIX'
import sys
from pathlib import Path
root = Path(sys.argv[1])
for src, dest, old, new in (
    ('fixed', 'bad_interp', b'/lib/ld-menios', b'/lib/xx-menios'),
    ('graph', 'no_library', b'libldleft.so', b'absentlib.so'),
    ('reloc-pie', 'no_symbol', b'check_imports', b'absent_symbol'),
):
    raw = (root/src).read_bytes()
    assert old in raw and len(old) == len(new)
    (root/dest).write_bytes(raw.replace(old, new))
PYFIX

# Link against version A, stage version B and exercise the original consumer.
for version in 1 2; do
  mkdir -p "$out/v$version"
  "$target" -shared -DVERSION=$version -Wl,-soname,libfixture.so.1 test/dynamic_elf/sdk_library.c -o "$out/v$version/libfixture.so.1"
done
MENIOS_LINK_MODE=dynamic MENIOS_ENABLE_SSE=1 "$target" -fno-builtin test/dynamic_elf/sdk_main.c -L"$out/v1" -l:libfixture.so.1 -lm -lpthread -o "$out/sdk-main"
readelf -lW "$out/sdk-main" | grep -Fq '/lib/ld-menios-x86-64.so.1'
for lib in "$out/sdk-main" "$out/v2/libfixture.so.1" build/sdk/lib/libmeniosc.so.1 build/sdk/lib/libm.so.1; do
  if readelf -dW "$lib" | grep NEEDED | grep -Ev '\[(libmeniosc.so.1|libm.so.1|libfixture.so.1)\]'; then
    echo "Unexpected runtime dependency in $lib" >&2
    exit 1
  fi
done
"$target" -shared -Wl,--defsym,zero_export=0 test/dynamic_elf/plugin.c -o "$out/plugin.so"
"$target" test/dynamic_elf/static_dl.c -ldl -o "$out/static-dl"
"$target" -shared -DTLS_PLUGIN -DBAD_IMPORT test/dynamic_elf/plugin.c -o "$out/bad-tls.so"
"$target" -shared -DTLS_PLUGIN test/dynamic_elf/plugin.c -o "$out/tls-plugin.so"
printf 'not an ELF object' > "$out/bad-plugin.so"
chmod +x "$out/bad-plugin.so"
MENIOS_LINK_MODE=dynamic "$target" -Wl,-E test/dynamic_elf/plugins_main.c -ldl -o "$out/plugins-main"
for mode in lazy missing-plt; do
  set --
  if test "$mode" = missing-plt; then set -- -DMISSING; fi
  MENIOS_BINDING=lazy MENIOS_ENABLE_SSE=1 "$target" -shared "$@" test/dynamic_elf/lazy_plugin.c -o "$out/$mode.so"
done
MENIOS_LINK_MODE=dynamic MENIOS_ENABLE_SSE=1 "$target" -Wl,-E test/dynamic_elf/binding.c -o "$out/binding"
"$target" -shared -DVERSION=19 test/dynamic_elf/text_pages.S test/dynamic_elf/pages.c -o "$out/pages.so"
"$target" -shared -DVERSION=23 test/dynamic_elf/text_pages.S test/dynamic_elf/pages.c -o "$out/pages-next.so"
MENIOS_LINK_MODE=dynamic "$target" test/dynamic_elf/sharing.c -o "$out/sharing"
