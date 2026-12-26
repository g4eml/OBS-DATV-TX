#!/bin/bash
# Cross-compiles the Windows plugin on Linux with MinGW-w64.
#   ./build-windows.sh <obs-studio source> <obs-deps folder> <unzipped OBS Windows release>
# The three must belong to the same OBS version.
set -e
SRC=$1 DEPS=$2 OBS=$3
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
B=build-windows; mkdir -p $B/obsinc
cat > $B/obsinc/obsconfig.h <<'H'
#pragma once
#define OBS_DATA_PATH "../../data"
#define OBS_PLUGIN_PATH "../../obs-plugins/64bit"
#define OBS_PLUGIN_DESTINATION "obs-plugins/64bit"
#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
H
for d in obs obs-frontend-api avcodec-62 avutil-60; do
  gendef - "$OBS/bin/64bit/$d.dll" > $B/$d.def 2>/dev/null
  x86_64-w64-mingw32-dlltool -d $B/$d.def -l $B/lib$d.a -D $d.dll
done
$CXX -std=c++17 -O3 -Wall -Wextra -Wno-attributes -Wno-unknown-pragmas -Wno-ignored-attributes -D_WIN32_WINNT=0x0A00 \
  -DNOMINMAX -DWIN32_LEAN_AND_MEAN -I$B/obsinc -isystem $SRC/libobs -isystem $SRC/frontend/api -isystem $DEPS/include \
  -shared -static -static-libgcc -static-libstdc++ -s -o $B/datv-tx.dll src/*.cpp \
  -L$B -lobs -lobs-frontend-api -lavcodec-62 -lavutil-60 -lws2_32
echo "Built $B/datv-tx.dll"
