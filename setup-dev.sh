#!/bin/bash
# Prepares Ubuntu 24.04 (native or WSL 2) for building and testing.
# Everything that is not an apt package goes into ./deps, about 1 GB.
set -e
cd "$(dirname "$0")"
OBS=33.0.3 OBSDEPS=2026-10-23
SUDO=; [ "$(id -u)" = 0 ] || SUDO=sudo
$SUDO apt-get update
$SUDO apt-get install -y git curl unzip zip cmake g++ pkg-config python3 ffmpeg \
  libobs-dev libavcodec-dev libavutil-dev libsimde-dev libiio0 libiio-dev libhackrf0 python3-numpy obs-studio \
  g++-mingw-w64-x86-64-posix mingw-w64-tools xvfb \
  libxml2-dev libserialport-dev libaio-dev libusb-1.0-0-dev libzstd-dev
mkdir -p deps; cd deps
# Windows build: OBS source (headers), its release DLLs, and matching FFmpeg headers
[ -d obs-src ] || git clone --depth 1 -b $OBS https://github.com/obsproject/obs-studio obs-src
[ -d obs-win ] || { curl -fL -o obs.zip https://github.com/obsproject/obs-studio/releases/download/$OBS/OBS-Studio-$OBS-Windows-x64.zip; unzip -q obs.zip -d obs-win; rm obs.zip; }
[ -d obs-deps ] || { curl -fL -o d.zip https://github.com/obsproject/obs-deps/releases/download/$OBSDEPS/windows-deps-$OBSDEPS-x64.zip; unzip -q d.zip -d obs-deps; rm d.zip; }
# For the hackrf.dll in the Windows package
[ -d hackrf-src ] || git clone --depth 1 -b v2026.01.3 https://github.com/greatscottgadgets/hackrf hackrf-src
# For the LimeSuite.dll in the Windows package
[ -d limesuite-src ] || git clone --depth 1 -b v23.11.0 https://github.com/myriadrf/LimeSuite limesuite-src
[ -d libusb-src ] || git clone --depth 1 -b v1.0.29 https://github.com/libusb/libusb libusb-src
# For the libiio.dll in the Windows package
[ -d libiio-src ] || git clone --depth 1 -b v0.26 https://github.com/analogdevicesinc/libiio libiio-src
[ -d libxml2-src ] || git clone --depth 1 -b v2.15.4 https://gitlab.gnome.org/GNOME/libxml2 libxml2-src
# Independent DVB-S2 receiver
[ -x leandvb ] || { git clone --depth 1 -b work https://github.com/pabr/leansdr; g++ -O3 -march=native -w -Ileansdr/src -DVERSION='"dev"' -DLEANSDR_EXTENSIONS leansdr/src/apps/leandvb.cc -o leandvb; }
# Pluto emulator
[ -d tinyiiod ] || { git clone --depth 1 https://github.com/analogdevicesinc/libtinyiiod tinyiiod; cmake -S tinyiiod -B tinyiiod/b -DBUILD_EXAMPLES=OFF -DCMAKE_INSTALL_PREFIX="$PWD/prefix"; cmake --build tinyiiod/b; cmake --install tinyiiod/b; }
[ -x iio-emu/b/iio-emu ] || { [ -d iio-emu ] || git clone --depth 1 https://github.com/analogdevicesinc/iio-emu; cmake -S iio-emu -B iio-emu/b -DCMAKE_PREFIX_PATH="$PWD/prefix" -DCMAKE_BUILD_RPATH="$PWD/prefix/lib" -DCMAKE_CXX_FLAGS="-I$PWD/prefix/include" -DCMAKE_EXE_LINKER_FLAGS="-L$PWD/prefix/lib"; cmake --build iio-emu/b; }
[ -f pluto.xml ] || curl -fL -o pluto.xml https://raw.githubusercontent.com/analogdevicesinc/pyadi-iio/main/test/emu/devices/pluto.xml
# MQTT broker for test/run-f5oeo.sh, unpacked only: installing it would start a service
[ -d mosquitto ] || { mkdir -p mq; (cd mq; apt-get download mosquitto libmosquitto1 libcjson1 libwebsockets19t64 libdlt2 libev4t64 libuv1t64; for f in *.deb; do dpkg -x "$f" ../mosquitto; done); }
echo "Ready. Next: ./test/run.sh and ./package-windows.sh"
