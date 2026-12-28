#!/bin/bash
# Cross-compiles libhackrf and libusb into one build-windows/hackrf.dll that needs
# nothing else, so Windows users do not have to find these libraries.
#   ./build-hackrf-dll.sh <hackrf source> <libusb source>
set -e
HACKRF=$(realpath "$1") USB=$(realpath "$2")
CC=${CC:-x86_64-w64-mingw32-gcc-posix}
V=$(git -C "$HACKRF" describe --tags | sed 's/^v//')
mkdir -p build-windows/hackrf; cd build-windows/hackrf; rm -f ./*.o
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
$CC -O2 -I"$USB/libusb" -I"$HACKRF/host/libhackrf/src" -DLIBRARY_VERSION="\"$V\"" -DLIBRARY_RELEASE="\"$V\"" -c "$HACKRF/host/libhackrf/src/hackrf.c"
$CC -shared -static -static-libgcc -s -o ../hackrf.dll ./*.o -lwinpthread -lsetupapi -lole32 -ladvapi32
{ echo "hackrf.dll contains libhackrf $V (github.com/greatscottgadgets/hackrf) and"
  echo "libusb $(git -C "$USB" describe --tags) (github.com/libusb/libusb), built by build-hackrf-dll.sh of"
  echo "github.com/g4eml/OBS-DATV-TX. Their licences follow."
  echo; echo "==== libhackrf ===="; sed -n '2,/\*\//p' "$HACKRF/host/libhackrf/src/hackrf.c" | grep -v '^\*/'
  echo "==== libusb ===="; cat "$USB/COPYING"; } > ../hackrf-licences.txt
echo "Built build-windows/hackrf.dll"
