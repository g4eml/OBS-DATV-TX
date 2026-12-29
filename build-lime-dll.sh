#!/bin/bash
# Cross-compiles LimeSuite and libusb into one build-windows/LimeSuite.dll that needs
# nothing else. Unlike Lime's own Windows version it talks to the LimeSDR Mini through
# libusb, as LimeSuite does on Linux, because FTDI's D3XX library is not free software.
# Only the C interface and the LimeSDR Mini are in it.
#   ./build-lime-dll.sh <LimeSuite source> <libusb source>
set -e
LIME=$(realpath "$1") USB=$(realpath "$2")
CC=${CC:-x86_64-w64-mingw32-gcc-posix} CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
V=$(git -C "$LIME" describe --tags | sed 's/^v//')
rm -rf build-windows/lime; mkdir -p build-windows/lime/src; cd build-windows/lime
cp -r "$LIME/src/." src/
# The parts for "unix" that are really for libusb
sed -i 's/__unix__/LIME_LIBUSB/' src/ConnectionFTDI/ConnectionFT601{.h,.cpp,Entry.cpp} src/FPGA_common/FPGA_Mini.cpp
# The thread handle of MinGW is not a Windows handle. The threads that feed the radio go first
sed -i 's/thread->native_handle()/pthread_gethandle(thread->native_handle())/; s/#include <windows.h>/#include <windows.h>\n#include <pthread.h>/' src/threadHelper/threadHelper.cpp
sed -i 's/ThreadPriority::NORMAL/ThreadPriority::HIGHEST/' src/protocols/Streamer.cpp src/ConnectionFTDI/ConnectionFT601Entry.cpp
# A device that is there but cannot be opened is otherwise skipped without a word
sed -i 's/if(libusb_open(devs\[i\], &tempDev_handle) != 0 || tempDev_handle == nullptr)/if(int e = libusb_open(devs[i], \&tempDev_handle)) lime::error("LimeSDR Mini cannot be opened: %s", libusb_error_name(e));\n                if(tempDev_handle == nullptr)/' src/ConnectionFTDI/ConnectionFT601Entry.cpp
grep -q 'cannot be opened' src/ConnectionFTDI/ConnectionFT601Entry.cpp
sed "s/@LIME_SUITE_VERSION@/$V-datv/; s/@BUILD_TIMESTAMP@//; s/@LIME_SUITE_SOVER@//" src/VersionInfo.in.cpp > src/VersionInfo.cpp
sed 's/@LIME_SUITE_ROOT@//' src/SystemResources.in.cpp > src/SystemResources.cpp
sed 's/#cmakedefine ENABLE_FTDI/#define ENABLE_FTDI/; /#cmakedefine/d' src/ConnectionRegistry/BuiltinConnections.in.cpp > src/BuiltinConnections.cpp
cat > config.h <<'H'
#define DEFAULT_VISIBILITY
#define PLATFORM_WINDOWS 1
#define HAVE_STRUCT_TIMESPEC 1
#define ENABLE_LOGGING 1
#define PRINTF_FORMAT(a, b) __attribute__((__format__(__printf__, a, b)))
#define _GNU_SOURCE 1
H
cat > compat.h <<'H'
#include <cstdint>
#include <cstdio>
#include <cstring>
typedef void *HANDLE;
static inline char *strerror_r(int e, char *b, size_t n) { return strerror_s(b, n, e) ? (char *)"" : b; }
H
INC="-Isrc $(find src -type d -not -name '*wxgui*' -not -path '*FTD3XX*' | sed 's/^/-I/' | tr '\n' ' ') -I$LIME/external/kissFFT -I$LIME/external/cpp-feather-ini-parser"
FILES="Logger ADF4002/ADF4002 lms7002m_mcu/MCU_BD lms7002m_mcu/MCU_File ConnectionRegistry/IConnection ConnectionRegistry/ConnectionHandle
  ConnectionRegistry/ConnectionRegistry lms7002m/LMS7002M_RegistersMap lms7002m/LMS7002M_parameters lms7002m/LMS7002M
  lms7002m/LMS7002M_RxTxCalibrations lms7002m/LMS7002M_BaseCalibrations lms7002m/mcu_dc_iq_calibration
  lms7002m/LMS7002M_filtersCalibration lms7002m/LMS7002M_gainCalibrations protocols/LMS64CProtocol protocols/Streamer
  protocols/ConnectionImages Si5351C/Si5351C API/lms7_api API/lms7_device API/LmsGeneric API/qLimeSDR API/LimeSDR_mini
  API/LimeSDR API/LimeNET_micro API/LimeSDR_PCIE API/LimeSDR_Core FPGA_common/FPGA_common FPGA_common/FPGA_Mini
  FPGA_common/FPGA_Q windowFunction threadHelper/threadHelper VersionInfo SystemResources BuiltinConnections
  ConnectionFTDI/ConnectionFT601 ConnectionFTDI/ConnectionFT601Entry"
{ for f in core descriptor hotplug io strerror sync os/events_windows os/threads_windows os/windows_common os/windows_usbdk os/windows_winusb; do
    echo "$CC -O2 -D_WIN32_WINNT=0x0A00 -I. -I$USB/libusb -I$USB/libusb/os -c $USB/libusb/$f.c -o usb_$(basename $f).o"
  done
  for f in $FILES; do
    echo "$CXX -std=gnu++14 -O2 -w -D_WIN32_WINNT=0x0A00 -DNOMINMAX -DLIME_LIBUSB -DNDEBUG -D_GNU_SOURCE -include compat.h -I. $INC -I$USB/libusb -c src/$f.cpp -o lime_$(basename $f).o"
  done
  echo "$CC -O2 -w -c $LIME/external/kissFFT/kiss_fft.c -o kiss_fft.o"
  for f in src/GFIR/*.c; do echo "$CC -O2 -w -Isrc/GFIR -c $f -o gfir_$(basename "${f%.*}").o"; done
} | xargs -P "$(nproc)" -I{} sh -c '{}'
$CXX -shared -static -static-libgcc -static-libstdc++ -s -o ../LimeSuite.dll ./*.o -lwinpthread -lsetupapi -lole32 -ladvapi32 -lws2_32
{ echo "LimeSuite.dll contains LimeSuite $V (github.com/myriadrf/LimeSuite), changed to use libusb on"
  echo "Windows, and libusb $(git -C "$USB" describe --tags) (github.com/libusb/libusb), built by build-lime-dll.sh of"
  echo "github.com/g4eml/OBS-DATV-TX. Their licences follow. LimeSuite also contains KISS FFT (BSD)."
  echo; echo "==== LimeSuite ===="; cat "$LIME/COPYING"
  echo "==== KISS FFT ===="; cat "$LIME/external/kissFFT/COPYING"
  echo "==== libusb ===="; cat "$USB/COPYING"; } > ../lime-licences.txt
echo "Built build-windows/LimeSuite.dll"
