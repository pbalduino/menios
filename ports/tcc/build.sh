#!/bin/sh
set -eu
root=$(pwd)
work="$root/build/ports"
archive="$root/vendor/tcc-dist/tcc-0.9.27.tar.bz2"
mkdir -p "$work"
echo "de23af78fca90ce32dff2dd45b3432b2334740bb9bb7b05bf60fdbfc396ceb9c  $archive" | sha256sum -c -
python3 -m tarfile -e "$archive" "$work"
src="$work/tcc-0.9.27"
export MENIOS_SDK_ROOT="$root/build/sdk" MENIOS_ENABLE_SSE=1
cd "$src"
patch -p1 < "$root/ports/tcc/menios.patch"
./configure --cpu=x86_64 --config-static --prefix=/usr
"$MENIOS_SDK_ROOT/bin/menios-gcc" -nostdinc -D__menios__ -I. -DTCC_TARGET_X86_64 -DCONFIG_TCC_STATIC \
  -DCONFIG_TCCDIR='"/usr/lib/tcc"' -DCONFIG_TCC_SYSINCLUDEPATHS='"{B}/include:/usr/include"' \
  -DONE_SOURCE=1 tcc.c -o tcc
gcc -m64 -fno-pie -ffreestanding -fno-stack-protector -O2 -c lib/libtcc1.c -o libtcc1.o
ar rcs libtcc1.a libtcc1.o
