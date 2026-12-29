#!/bin/bash
# Cross-compiles libiio 0.x, libusb and libxml2 into one build-windows/libiio.dll that needs
# nothing else, so users of a Pluto only have to install its USB driver.
# USB and network only: no serial port, no discovery on the network, no compressed descriptions.
#   ./build-libiio-dll.sh <libiio source> <libusb source> <libxml2 source>
set -e
IIO=$(realpath "$1") USB=$(realpath "$2") XML=$(realpath "$3")
CC=${CC:-x86_64-w64-mingw32-gcc-posix}
V=$(git -C "$IIO" describe --tags | sed 's/^v//')
rm -rf build-windows/libiio; mkdir -p build-windows/libiio/src; cd build-windows/libiio; B=$PWD
cp -r "$IIO/." src/
# With MinGW it would change the locale of everything in the process that uses the same C library,
# for a moment, for each number. Use what it does with Microsoft's compiler
sed -i 's/^#if defined(__MINGW32__) || (!defined(_WIN32) \&\& !defined(HAS_NEWLOCALE))/#if !defined(_WIN32) \&\& !defined(HAS_NEWLOCALE)/' src/utilities.c
! grep -q __MINGW32__ src/utilities.c
sed -i 's/<Windows.h>/<windows.h>/' src/*.c
cat > config.h <<'H'
#define DEFAULT_VISIBILITY
#define PLATFORM_WINDOWS 1
#define HAVE_STRUCT_TIMESPEC 1
#define ENABLE_LOGGING 1
#define PRINTF_FORMAT(a, b) __attribute__((__format__(__printf__, a, b)))
#define _GNU_SOURCE 1
H
for f in core descriptor hotplug io strerror sync os/events_windows os/threads_windows os/windows_common os/windows_usbdk os/windows_winusb; do
  $CC -O2 -D_WIN32_WINNT=0x0A00 -I. -I"$USB/libusb" -I"$USB/libusb/os" -c "$USB/libusb/$f.c" &
  jobs+=($!)
done
for j in "${jobs[@]}"; do wait "$j"; done
x86_64-w64-mingw32-ar rcs libusb-1.0.a ./*.o
COMMON=(-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=AMD64 -DCMAKE_C_COMPILER="$CC" -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres
  -DCMAKE_BUILD_TYPE=Release)
cmake -S "$XML" -B xml "${COMMON[@]}" -DBUILD_SHARED_LIBS=OFF -DCMAKE_C_FLAGS=-w $(for o in CATALOG DEBUG DOCS HTML HTTP ICONV ICU LEGACY \
  MODULES PROGRAMS PYTHON READLINE REGEXPS RELAXNG SCHEMAS SCHEMATRON TESTS THREAD_ALLOC VALID WRITER XINCLUDE XPATH XPTR ZLIB; do
  echo "-DLIBXML2_WITH_$o=OFF"; done) > xml.log
cmake --build xml -j"$(nproc)" >> xml.log
cmake -S src -B iio "${COMMON[@]}" -DCMAKE_C_FLAGS="-w -D_WIN32_WINNT=0x0A00 -DLIBXML_STATIC" \
  -DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -s" -DCMAKE_C_STANDARD_LIBRARIES="$B/libusb-1.0.a -lws2_32 -liphlpapi -lbcrypt -lsetupapi -lole32 -ladvapi32 -lwinpthread" \
  -DWITH_TESTS=OFF -DWITH_ZSTD=OFF -DWITH_SERIAL_BACKEND=OFF -DWITH_XML_BACKEND=ON -DWITH_NETWORK_BACKEND=ON -DWITH_USB_BACKEND=ON -DHAVE_DNS_SD=OFF \
  -DLIBUSB_LIBRARIES="$B/libusb-1.0.a" -DLIBUSB_INCLUDE_DIR="$USB/libusb" \
  -DLIBXML2_LIBRARY="$(ls "$B"/xml/libxml2*.a)" -DLIBXML2_LIBRARIES="$(ls "$B"/xml/libxml2*.a)" -DLIBXML2_INCLUDE_DIR="$XML/include;$B/xml" > iio.log
cmake --build iio -j"$(nproc)" >> iio.log
cp "$(find iio -name 'libiio*.dll')" ../libiio.dll
{ echo "libiio.dll contains libiio $V (github.com/analogdevicesinc/libiio), libusb $(git -C "$USB" describe --tags)"
  echo "(github.com/libusb/libusb) and libxml2 $(git -C "$XML" describe --tags) (gitlab.gnome.org/GNOME/libxml2), built by"
  echo "build-libiio-dll.sh of github.com/g4eml/OBS-DATV-TX. Their licences follow. Another libiio.dll"
  echo "0.x for 64-bit Windows can be put in its place."
  echo; echo "==== libiio ===="; cat "$IIO/COPYING.txt"
  echo "==== libusb ===="; cat "$USB/COPYING"
  echo "==== libxml2 ===="; cat "$XML/Copyright"; } > ../libiio-licences.txt
echo "Built build-windows/libiio.dll"
