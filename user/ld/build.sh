#!/bin/sh
set -eu
out=$1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for src in user/ld/*.c user/ld/entry.S; do
  cc -Iinclude -std=gnu11 -Os -ffreestanding -fno-builtin -fno-stack-protector -fPIC -fvisibility=hidden -mno-red-zone -c "$src" -o "$work/$(basename "$src").o"
done
ld -shared -Bsymbolic -z noexecstack -z defs --hash-style=sysv -e _start -o "$work/ld.so" "$work"/*.o
if readelf -rWd "$work/ld.so" | grep -Eq 'R_X86_64_|\(NEEDED\)'; then
  echo "unexpected interpreter bootstrap dependency or relocation" >&2
  exit 1
fi
mkdir -p "$(dirname "$out")"
cp "$work/ld.so" "$out"
