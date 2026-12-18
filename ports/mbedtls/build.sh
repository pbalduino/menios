#!/bin/sh
set -eu
root=$(pwd)
export MENIOS_SDK_ROOT="$root/build/sdk"
archive="$root/vendor/mbedtls-dist/mbedtls-3.6.8.tar.bz2"
echo "bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b  $archive" | sha256sum -c -
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 -m tarfile -e "$archive" "$work"
src="$work/mbedtls-3.6.8"
cp ports/mbedtls/mbedtls_config.h "$src/include/mbedtls/mbedtls_config.h"
cc="$MENIOS_SDK_ROOT/bin/menios-gcc"
make -C "$src/library" -j4 CC="$cc" CFLAGS="-Os -nostdinc -U__linux__ -ffunction-sections -fdata-sections" \
  libmbedcrypto.a libmbedx509.a libmbedtls.a
for part in platform client trust; do
  "$cc" -Os -nostdinc -I"$src/include" -c "ports/mbedtls/$part.c" -o "$work/menios_$part.o"
done
ar rcs "$src/library/libmbedcrypto.a" "$work/menios_platform.o"
ar rcs "$src/library/libmbedx509.a" "$work/menios_trust.o"
ar rcs "$work/libmeniostls.a" "$work/menios_client.o"
cp -R "$src/include/mbedtls" "$src/include/psa" "$MENIOS_SDK_ROOT/include/"
cp "$src"/library/libmbed*.a "$MENIOS_SDK_ROOT/lib/"
mkdir -p "$MENIOS_SDK_ROOT/share/doc/mbedtls"
cp "$src/LICENSE" "$MENIOS_SDK_ROOT/share/doc/mbedtls/"
cp "$work/libmeniostls.a" "$MENIOS_SDK_ROOT/lib/"
