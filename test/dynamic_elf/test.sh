#!/bin/sh
set -eu
out=${1:-build/test/dynamic-elf}
mkdir -p "$out"
cc -Iinclude -std=gnu11 test/dynamic_elf/metadata.c -o "$out/metadata-test"
"$out/metadata-test" valid
for name in truncated unterminated strings unsupported cycle; do
  status=0
  "$out/metadata-test" "$name" || status=$?
  test "$status" = 127
done
