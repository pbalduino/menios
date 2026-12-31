#!/bin/sh
set -eu
archive=$1
output=$2
port=$(pwd)/ports/wchar
printf '%s  %s\n' a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4 "$archive" | sha256sum -c -
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar -xf "$archive" -C "$work"
src=$work/musl-1.2.5
patch -s -d "$src" -p1 < "$port/stdio.patch"
cp "$port/format.c" "$src/src/internal/format.c"
make -C "$src" -f "$port/wchar.mk" -j4 ARCH=x86_64 \
    CFLAGS="-O2 -fno-stack-protector ${MENIOS_PIC:--fno-pie} -m64 -mno-red-zone -Wa,--noexecstack" wide.o
# Only the wide-string ABI and the two formatter entry points cross this boundary.
# Internal references to musl FILE operations must never resolve to SDK stdio.
mkdir -p "$(dirname "$output")"
"$OBJCOPY" --keep-global-symbol='wcs*' --keep-global-symbol='wmem*' --wildcard \
    --keep-global-symbol=__menios_format_wstream --keep-global-symbol=vswprintf \
    --keep-global-symbol=__menios_fp_snprintf --keep-global-symbol=vswscanf --redefine-sym ___errno_location=__menios_wide_errno_location \
    "$src/wide.o" "$output.tmp"
mv "$output.tmp" "$output"
