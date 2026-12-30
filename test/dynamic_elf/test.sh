#!/bin/sh
set -eu
out=${1:-build/test/dynamic-elf}
mkdir -p "$out"
cc -Iinclude -std=gnu11 test/dynamic_elf/metadata.c user/ld/relocate.c -o "$out/metadata-test"
"$out/metadata-test" valid
"$out/metadata-test" reloc-valid
for name in truncated unterminated strings unsupported cycle reloc-target reloc-size reloc-index reloc-type; do
  status=0
  "$out/metadata-test" "$name" || status=$?
  test "$status" = 127
done
