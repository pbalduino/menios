#!/bin/sh
set -eu

archive=$1
output=$2
rules=$(pwd)/ports/libm/libm.mk
digest=a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4
printf '%s  %s\n' "$digest" "$archive" | sha256sum -c -

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar -xzf "$archive" -C "$work"
src=$work/musl-1.2.5
make -j4 -C "$src" -f "$rules" CC="$CC" AR="$AR" ARCH=x86_64 'SRC_DIRS=./src/math ./src/fenv' \
    CFLAGS="-O2 -ffp-contract=off -fno-stack-protector ${MENIOS_PIC:--fno-pie} -m64 -mno-red-zone -Wa,--noexecstack" \
    menios-libm.a
sdk_lib=$(dirname "$output")
notices=$sdk_lib/../share/doc/musl
mkdir -p "$sdk_lib"
if [ -z "${MENIOS_PIC:-}" ]; then
    mkdir -p "$notices"
    cp vendor/musl-dist/COPYRIGHT vendor/musl-dist/MATH-NOTICES "$notices/"
fi
cp "$src/menios-libm.a" "$output.tmp"
mv "$output.tmp" "$output"
