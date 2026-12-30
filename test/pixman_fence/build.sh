#!/bin/sh
# Cross-build the upstream regression without installing Pixman in the image.
set -eu
archive=${1:?pass the Pixman 0.46.4 release tar.gz}
printf '%s  %s\n' d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c "$archive" | sha256sum -c -
root=$(pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar xzf "$archive" -C "$work"
src="$work/pixman-0.46.4"
patch -d "$src" -p1 < test/pixman_fence/wait-status.patch
sdk="$root/build/sdk"
out="$root/build/test/pixman-fence"
mkdir -p "$out"
cat >"$work/cross" <<CROSS
[binaries]
c = '$sdk/bin/menios-gcc'
ar = 'ar'
strip = 'strip'
[host_machine]
system = 'menios'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
[properties]
needs_exe_wrapper = true
[built-in options]
c_args = ['-nostdinc','-idirafter','$(gcc -print-file-name=include)','-U__linux__','-D__menios__','-ffunction-sections','-fdata-sections']
c_link_args = ['-Wl,--gc-sections']
CROSS
export MENIOS_ENABLE_SSE=1
for mode in scalar sse2; do
  build="$work/$mode"
  simd=disabled
  if test "$mode" = sse2; then simd=enabled; fi
  meson setup "$build" "$src" --cross-file "$work/cross" --default-library static -Dmmx=disabled -Dsse2="$simd" -Dssse3=disabled -Dtests=enabled -Ddemos=disabled -Dgtk=disabled -Dlibpng=disabled -Dopenmp=disabled
  ninja -C "$build" -j4 test/fence-image-self-test
  cp "$build/test/fence-image-self-test" "$out/fence-$mode"
  "$sdk/bin/menios-gcc" -DHAVE_CONFIG_H -I"$build/pixman" -I"$src/pixman" -I"$src/test/utils" -Wl,--gc-sections test/pixman_fence/composite.c "$build/test/utils/libtestutils.a" "$build/pixman/libpixman-1.a" "$sdk/lib/libm.a" -o "$out/composite-$mode"
done
