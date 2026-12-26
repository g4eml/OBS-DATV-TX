#!/bin/bash
# Builds the Windows plugin and dist/datv-tx-windows-obs33.zip
set -e
cd "$(dirname "$0")"
./build-windows.sh "$PWD/deps/obs-src" "$PWD/deps/obs-deps" "$PWD/deps/obs-win"
mkdir -p dist/w/datv-tx/data/libiio
cp build-windows/datv-tx.dll dist/w/datv-tx/
cp README.md LICENSE dist/w/
echo "Optional: put libiio.dll (0.x) or libiio1.dll (1.x), and the DLLs that come with it, here to give the plugin its own copy." > dist/w/datv-tx/data/libiio/README.txt
(cd dist/w && zip -qr -FS ../datv-tx-windows-obs33.zip .)
echo "Packaged dist/datv-tx-windows-obs33.zip"
