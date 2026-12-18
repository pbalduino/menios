#!/bin/sh
# Run from the repository root on Linux, after make sdk.
set -eu
root=$(pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
source="$work/curl-8.24.0"
archive="$root/vendor/curl-dist/curl-8.24.0.tar.xz"
echo "fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174  $archive" | sha256sum -c -
python3 -m tarfile -e "$archive" "$work"
patch -s -d "$source" -p1 < "$root/ports/curl/menios.patch"
export MENIOS_SDK_ROOT="$root/build/sdk" MENIOS_ENABLE_SSE=1
export CC="$MENIOS_SDK_ROOT/bin/menios-gcc"
export AR="$MENIOS_SDK_ROOT/bin/menios-ar" RANLIB="$MENIOS_SDK_ROOT/bin/menios-ranlib"
export CPPFLAGS="-include sys/select.h -nostdinc -isystem $MENIOS_SDK_ROOT/include"
export PKG_CONFIG_LIBDIR="$MENIOS_SDK_ROOT/lib/pkgconfig" PKG_CONFIG_PATH=
mkdir -p "$work/curl-target"
cd "$work/curl-target"
"$source/configure" --host=x86_64-unknown-none --build=x86_64-pc-linux-gnu \
  --disable-shared --enable-static --with-mbedtls="$MENIOS_SDK_ROOT" --with-ca-bundle=/etc/tls-ca.pem --without-ca-path --disable-ipv6 --disable-threaded-resolver \
  --disable-docs --disable-websockets --disable-ipfs --disable-ldap --disable-ldaps --disable-ftp --disable-file --disable-rtsp --disable-dict \
  --disable-telnet --disable-tftp --disable-pop3 --disable-imap --disable-smtp --disable-gopher \
  --disable-mqtt --disable-unix-sockets --disable-manual --without-zlib \
  --without-brotli --without-zstd --without-libidn2 --without-libpsl --without-libssh2 \
  --without-nghttp2 --without-nghttp3 --without-ngtcp2 --without-libgsasl \
  --prefix="$MENIOS_SDK_ROOT"
make -C lib -j4 libcurl.la
make -C src -j4 curl
make -C include install
install -m644 lib/.libs/libcurl.a "$MENIOS_SDK_ROOT/lib/libcurl.a"
install -m755 src/curl "$root/build/obj/usermode/curl.elf"
