#!/bin/bash
# Builds the Windows plugin and dist/datv-tx-windows-obs33.zip
set -e
cd "$(dirname "$0")"
./build-windows.sh "$PWD/deps/obs-src" "$PWD/deps/obs-deps" "$PWD/deps/obs-win" & PLUGIN=$!
./build-lime-dll.sh "$PWD/deps/limesuite-src" "$PWD/deps/libusb-src" & LIME=$!
./build-libiio-dll.sh "$PWD/deps/libiio-src" "$PWD/deps/libusb-src" "$PWD/deps/libxml2-src" & IIO=$!
./build-hackrf-dll.sh "$PWD/deps/hackrf-src" "$PWD/deps/libusb-src"
wait $LIME
wait $IIO
wait $PLUGIN
mkdir -p dist/w/datv-tx/data/libiio dist/w/datv-tx/data/hackrf dist/w/datv-tx/data/lime
cp build-windows/hackrf.dll dist/w/datv-tx/data/hackrf/
cp build-windows/hackrf-licences.txt dist/w/datv-tx/data/hackrf/LICENCES.txt
cp build-windows/LimeSuite.dll build-windows/LimeSuite-ftdi.dll build-windows/FTD3XX.dll dist/w/datv-tx/data/lime/
cp build-windows/lime-licences.txt dist/w/datv-tx/data/lime/LICENCES.txt
cp build-windows/datv-tx.dll dist/w/datv-tx/
cp README.md LICENSE dist/w/
rm -f dist/w/datv-tx/data/libiio/README.txt # from before 1.5.0
cp build-windows/libiio.dll dist/w/datv-tx/data/libiio/
cp build-windows/libiio-licences.txt dist/w/datv-tx/data/libiio/LICENCES.txt
(cd dist/w && zip -qr -FS ../datv-tx-windows-obs33.zip .)
echo "Packaged dist/datv-tx-windows-obs33.zip"
