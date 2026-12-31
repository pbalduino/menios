#!/bin/sh
set -eu
out=${1:-build/test/dynamic-elf}
mkdir -p "$out"
cc -DMENIOS_LOADER_TEST -Iinclude -std=gnu11 test/dynamic_elf/metadata.c user/ld/relocate.c user/ld/hooks.c user/ld/tls.c user/ld/runtime.c user/ld/plt.S -o "$out/metadata-test"
"$out/metadata-test" valid
"$out/metadata-test" reloc-valid
"$out/metadata-test" hooks-valid
"$out/metadata-test" tls-valid
for name in plt-index plt-target plt-type reloc-tls-offset reloc-tls-negative reloc-tls-module reloc-tls-late-ie tls-image tls-align tls-size tls-limit truncated unterminated strings unsupported cycle reloc-target reloc-size reloc-index reloc-type hooks-size hooks-pointer; do
  status=0
  "$out/metadata-test" "$name" || status=$?
  test "$status" = 127
done
