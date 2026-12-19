#!/bin/sh
# Cross-build the release tarball with its generated parser and bundled regex engine.
set -eu
archive=$1
output=$2
MENIOS_SDK_ROOT=$(cd "$3" && pwd)
export MENIOS_SDK_ROOT
export MENIOS_ENABLE_SSE=1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
printf '%s  %s\n' 71b8d6e8f5fe81f6c6d0d110e3892251f6ce76ed095abd315e26e6e1193af3af "$archive" | sha256sum -c -
tar -xzf "$archive" -C "$work"
src=$work/jq-1.8.2
patch -s -d "$src" -p1 < ports/jq/menios.patch

# Autoconf probes explicitly link -lc. Resolve it to the target runtime.
mkdir "$work/lib" "$work/bin"
# Put just the cross wrappers on PATH. Other SDK programs can be guest executables.
for tool in menios-gcc menios-ar menios-ranlib; do
  ln -s "$MENIOS_SDK_ROOT/bin/$tool" "$work/bin/$tool"
done
ln -s "$MENIOS_SDK_ROOT/lib/libmeniosc.a" "$work/lib/libc.a"
export LIBRARY_PATH="$work/lib"
export PATH="$work/bin:$PATH" CC=menios-gcc AR=menios-ar RANLIB=menios-ranlib
export CPPFLAGS='-nostdinc -D__menios__ -D_GNU_SOURCE -U__linux__' CFLAGS='-O2 -g0' LIBS=-lpthread
export LC_ALL=C
(
  cd "$src"
  ./configure --host=x86_64-unknown-none --build=x86_64-pc-linux-gnu \
    --disable-docs --disable-shared --enable-static --enable-all-static --with-oniguruma=builtin
  make -C vendor/oniguruma/src -j4 libonig.la
  make -j4 src/builtin.inc src/config_opts.inc src/version.h
  make -j4 jq
)
mkdir -p "$(dirname "$output")"
install -m755 "$src/jq" "$output.tmp"
mv "$output.tmp" "$output"
