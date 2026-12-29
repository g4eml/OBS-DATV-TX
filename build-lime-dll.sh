#!/bin/bash
# Cross-compiles LimeSuite twice, because the driver of a LimeSDR Mini on Windows decides
# which library reaches it:
#   LimeSuite-ftdi.dll  for FTDI's own driver up to 1.3, the usual one. Needs FTDI's FTD3XX.dll, which
#                       LimeSuite's source contains and which may be passed on (see FTD3XX.h)
#   LimeSuite.dll       with libusb, for drivers based on WinUSB (FTDI's 1.4) and libusbK
# Only the C interface and the LimeSDR Mini are in them.
#   ./build-lime-dll.sh <LimeSuite source> <libusb source>
set -e
LIME=$(realpath "$1") USB=$(realpath "$2")
CC=${CC:-x86_64-w64-mingw32-gcc-posix} CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
V=$(git -C "$LIME" describe --tags | sed 's/^v//')
rm -rf build-windows/lime; mkdir -p build-windows/lime/src; cd build-windows/lime
cp -r "$LIME/src/." src/
# The parts for "unix" that are really for libusb
sed -i 's/__unix__/LIME_LIBUSB/' src/ConnectionFTDI/ConnectionFT601{.h,.cpp,Entry.cpp} src/FPGA_common/FPGA_Mini.cpp
# With WinUSB libusb cannot reset the radio, only its pipes, and that jams the FT601 until it is
# unplugged. With libusbK it really resets it
sed 's|^\t// Reset any available pipe (except control)|\tif (sub_api == SUB_API_WINUSB)\n\t\treturn LIBUSB_SUCCESS;\n\n&|' "$USB/libusb/os/windows_winusb.c" > windows_winusb.c
grep -q 'if (sub_api == SUB_API_WINUSB)' windows_winusb.c
# Corrections: it released the wrong list entry when a transfer could not be started, and see below
python3 - src/ConnectionFTDI/ConnectionFT601.cpp <<'P'
import sys
s = open(sys.argv[1], encoding="utf-8", errors="surrogateescape", newline="").read()
a, b = s.split('lime::error("ERROR BEGIN DATA SENDING %d", ftStatus);')
b = b.replace("contexts[i].used = false;", "contextsToSend[i].used = false;", 1)
# Answers that another program did not collect would be taken for ours
old = "    FT_SetStreamPipe(ctrlRdEp,64);"
assert b.count(old) + a.count(old) == 1
drain = """    {
        unsigned char left[64];
        for (int n = 0, got; n < 100 && libusb_bulk_transfer(dev_handle, ctrlRdEp, left, 64, &got, 20) == 0; n++);
    }
"""
a, b = a.replace(old, old + "\n" + drain), b.replace(old, old + "\n" + drain)
# With WinUSB about one start in ten had a command that was not sent in time, and LimeSuite went on
# without it. Nothing of it was sent, so it can be repeated
old = "    libusb_bulk_transfer(dev_handle, ctrlWrEp, wbuffer, length, &actual, timeout_ms);"
assert a.count(old) == 1 and b.count(old) == 0
a = a.replace(old, """    for (int n = 0; n < 5 && libusb_bulk_transfer(dev_handle, ctrlWrEp, wbuffer, length, &actual, timeout_ms) == LIBUSB_ERROR_TIMEOUT && actual == 0; n++)
        lime::warning("a command was not sent in time, attempt %d", n + 1);""")
open(sys.argv[1], "w", encoding="utf-8", errors="surrogateescape", newline="").write(a + 'lime::error("ERROR BEGIN DATA SENDING %d", (int)ftStatus);' + b)
P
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
{ for f in core descriptor hotplug io strerror sync os/events_windows os/threads_windows os/windows_common os/windows_usbdk; do
    echo "$CC -O2 -D_WIN32_WINNT=0x0A00 -I. -I$USB/libusb -I$USB/libusb/os -c $USB/libusb/$f.c -o usb_$(basename $f).o"
  done
  echo "$CC -O2 -D_WIN32_WINNT=0x0A00 -I. -I$USB/libusb -I$USB/libusb/os -c windows_winusb.c -o usb_windows_winusb.o"
  for f in $FILES; do
    X="$CXX -std=gnu++14 -O2 -w -D_WIN32_WINNT=0x0A00 -DNOMINMAX -DNDEBUG -D_GNU_SOURCE -include compat.h -I. $INC -c src/$f.cpp"
    case $f in
      *FT601* | *FPGA_Mini) # these know the difference
        echo "$X -DLIME_LIBUSB -I$USB/libusb -o libusb_$(basename $f).o"
        echo "$X -Isrc/ConnectionFTDI/FTD3XXLibrary -o ftdi_$(basename $f).o" ;;
      *) echo "$X -o lime_$(basename $f).o" ;;
    esac
  done
  echo "$CC -O2 -w -c $LIME/external/kissFFT/kiss_fft.c -o kiss_fft.o"
  for f in src/GFIR/*.c; do echo "$CC -O2 -w -Isrc/GFIR -c $f -o gfir_$(basename "${f%.*}").o"; done
} | xargs -P "$(nproc)" -I{} sh -c '{}'
LINK="$CXX -shared -static -static-libgcc -static-libstdc++ -s"
$LINK -o ../LimeSuite.dll usb_*.o libusb_*.o lime_*.o kiss_fft.o gfir_*.o -lwinpthread -lsetupapi -lole32 -ladvapi32 -lws2_32
D3XX=$LIME/src/ConnectionFTDI/FTD3XXLibrary
gendef - "$D3XX/x64/FTD3XX.dll" > d3xx.def 2>/dev/null
x86_64-w64-mingw32-dlltool -d d3xx.def -l libd3xx.a -D FTD3XX.dll
$LINK -o ../LimeSuite-ftdi.dll ftdi_*.o lime_*.o kiss_fft.o gfir_*.o -L. -ld3xx -lwinpthread -lws2_32
cp "$D3XX/x64/FTD3XX.dll" ..
{ echo "LimeSuite.dll and LimeSuite-ftdi.dll contain LimeSuite $V (github.com/myriadrf/LimeSuite), with"
  echo "small changes. LimeSuite.dll also contains libusb $(git -C "$USB" describe --tags) (github.com/libusb/libusb), built by build-lime-dll.sh of"
  echo "github.com/g4eml/OBS-DATV-TX. Their licences follow. LimeSuite also contains KISS FFT (BSD)."
  echo; echo "==== LimeSuite ===="; cat "$LIME/COPYING"
  echo "==== KISS FFT ===="; cat "$LIME/external/kissFFT/COPYING"
  echo "==== FTD3XX.dll, by FTDI, unchanged from the LimeSuite source. It is not free software ===="
  tr -d '\r' < "$D3XX/FTD3XX.h" | sed -n '3,/WHQL/p;/WHQL/{n;p;q}' | iconv -f cp1252 -t utf-8
  echo "==== libusb ===="; cat "$USB/COPYING"; } > ../lime-licences.txt
echo "Built build-windows/LimeSuite.dll and LimeSuite-ftdi.dll"
