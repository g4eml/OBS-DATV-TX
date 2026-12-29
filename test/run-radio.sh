#!/bin/bash
# HackRF One or LimeSDR Mini on real radio: the Windows plugin in the OBS libraries ->
# the radio -> attenuator -> receiver of a Pluto -> DVB-S / DVB-S2 receiver.
# The recording needs at least 3 samples per symbol.
#   test/run-radio.sh hackrf|lime|pluto ['{"extra":"settings"}'] [symbol rate in S/s] [recording rate / symbol rate] [crash]
# Run it in WSL 2. THIS TRANSMITS: connect the radio to the Pluto's RX port through
# 40 dB or more, never to an antenna. The radio stays on Windows (not attached to
# WSL: USB/IP does not carry a HackRF's transmit data) and the Pluto is used over the network.
# "pluto" transmits with the Pluto itself and the libiio.dll of the package, and records what
# leaks into its own receiver: a dummy load on TX, nothing on RX. The recording rate is then
# the one of the transmitter. The plugin gets the address in {"uri":"usb:"}.
# LIBIIO=directory uses the libiio.dll in there instead, to compare.
# PLUTO=ip:192.168.2.1  RXGAIN=20  SECONDS_REC=1.2
set -e
cd "$(dirname "$0")/.."
D=$PWD/deps; R=$1; T=$D/run-$R; EXTRA=${2:-"{}"}; SR=${3:-333000}; OSR=${4:-8}
if [ "$R" = pluto ]; then OSR=4; while [ $((SR * OSR)) -lt 2200000 ]; do OSR=$((OSR + 1)); done; [ $((SR * OSR)) -le 4100000 ] || OSR=2; fi
RATE=$((SR * OSR)); mkdir -p "$T"
W=$(wslpath "$(cd /mnt/c && cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r')")/datv-tx-test
case $R in hackrf) DLL=hackrf.dll;; lime) DLL=LimeSuite.dll;; pluto) DLL=libiio.dll;; *) echo "Which radio? hackrf, lime or pluto"; exit 1;; esac
[ -f build-windows/datv-tx.dll ] && [ -f build-windows/$DLL ] || { echo "Run ./package-windows.sh first"; exit 1; }
# A copy on the Windows disk: loading the DLLs from the WSL disk takes half a minute
DATA=$R; [ $R != pluto ] || DATA=libiio
[ $R != pluto ] || rm -f "$W/plugin/data/libiio/"*.dll
mkdir -p "$W/bin/64bit" "$W/plugin/data/$DATA"
[ -f "$W/bin/64bit/obs.dll" ] || cp "$D"/obs-win/bin/64bit/*.dll "$W/bin/64bit/"
[ -d "$W/data/libobs" ] || { mkdir -p "$W/data"; cp -r "$D/obs-win/data/libobs" "$W/data/"; }
cp build-windows/datv-tx.dll "$W/plugin/"; cp build-windows/$DLL "$W/plugin/data/$DATA/"
[ $R != pluto ] || [ -z "$LIBIIO" ] || cp "$LIBIIO"/*.dll "$W/plugin/data/$DATA/"
[ $R != lime ] || cp build-windows/LimeSuite-ftdi.dll build-windows/FTD3XX.dll "$W/plugin/data/$R/"
[ test/pluto_rx.c -ot "$T/pluto_rx" ] || gcc -O2 test/pluto_rx.c -o "$T/pluto_rx" -liio -lm
[ test/pluto_state.c -ot "$T/pluto_state" ] || gcc -O2 test/pluto_state.c -o "$T/pluto_state" -liio
[ test/winhost.cpp -ot "$T/winhost.exe" ] || x86_64-w64-mingw32-g++-posix -std=c++17 -O2 -w -D_WIN32_WINNT=0x0A00 -Ibuild-windows/obsinc \
  -isystem "$D/obs-src/libobs" -isystem "$D/obs-deps/include" test/winhost.cpp -static -o "$T/winhost.exe" -Lbuild-windows -lobs
cp "$T/winhost.exe" "$W/bin/64bit/"
FREQ=$(python3 - "$EXTRA" "$SR" "$W/settings.json" "$R" <<'P'
import json, sys
s = {"callsign": "TEST", "mode": sys.argv[4], "channel": 0, "freq_mhz": 437, "gain_db": -30, "video_format": "h264", "video_codec": "libx264", "effort": 0, "symbol_rate_ks": int(sys.argv[2]) // 1000}
s.update(json.loads(sys.argv[1])); json.dump(s, open(sys.argv[3], "w")); print(round(s["freq_mhz"] * 1e6))
P
)
cd "$W/bin/64bit"
./winhost.exe ../../plugin/datv-tx.dll ../../plugin/data ../../settings.json "${RUN_SECONDS:-$([ $R = lime ] && echo 9 || echo 6)}" $5 > "$T/obs.log" 2>&1 & H=$!
for i in $(seq 100); do grep -qE 'per symbol|last error' "$T/obs.log" && break; sleep 0.1; done; sleep 1.5
# Beside the signal: the Pluto's own DC and I/Q correction spoils one that is within a few kHz of its centre
OFF=$((SR * 3 / 4)); [ $OSR != 2 ] || OFF=$((SR / 10))
"$T/pluto_rx" "${PLUTO:-ip:192.168.2.1}" $((FREQ + OFF)) $RATE $((SR * 7 / 2 > 200000 ? SR * 7 / 2 : 200000)) "${RXGAIN:-20}" "${SECONDS_REC:-1.2}" "$T/air.iq"
wait $H || true
cd "$D/.."
[ $R != pluto ] || "$T/pluto_state" "${PLUTO:-ip:192.168.2.1}" || echo "NOT SILENT AFTER THE STOP"
if [ $OSR = 2 ]; then # measure.py needs more samples per symbol
  python3 - "$T/air.iq" <<'P'
import sys, numpy as np
d = np.fromfile(sys.argv[1], np.int16).astype(np.float32); x = d[::2] + 1j * d[1::2]; n = len(x)
F = np.fft.fft(x); y = np.fft.ifft(np.concatenate([F[:n // 2], np.zeros(n), F[n // 2:]])) * 2
o = np.empty(4 * n, np.float32); o[::2], o[1::2] = y.real, y.imag; o.round().clip(-32767, 32767).astype(np.int16).tofile(sys.argv[1])
P
  RATE=$((RATE * 2))
fi
grep -E '\[datv-tx\]|leaks|error|crash|not loaded' "$T/obs.log" | tr -d '\r'
RX=$(python3 -c 'import json, sys
s = json.loads(sys.argv[1])
print("--standard DVB-S --viterbi --roll-off 0.35 --cr " + s.get("fec", "2/3") if s.get("standard") == "DVB-S"
      else "--standard DVB-S2 --ldpc-bf 100 --roll-off %.2f" % (s.get("rolloff", 20) / 100))' "$EXTRA")
RO=$(python3 -c 'import json, sys; s = json.loads(sys.argv[1]); print(.35 if s.get("standard") == "DVB-S" else s.get("rolloff", 20) / 100)' "$EXTRA")
BITS=2; [[ $EXTRA == *8PSK* ]] && BITS=3
python3 test/measure.py "$T/air.iq" "$T/norm.iq" $RATE $SR $RO $BITS $OFF
for M in "" .mirrored; do
  "$D/leandvb" --s16 -f $RATE --sr $SR $RX --sampler rrc --fastlock < "$T/norm.iq$M" > "$T/air.ts$M" 2> "$T/rx.log$M" &
done; wait
[[ $EXTRA == *DVB-S\"* ]] || echo "packets with a mirrored spectrum (must be 0; DVB-S receivers accept both): $(($(stat -c %s "$T/air.ts.mirrored") / 188))"
BR=$(sed -nE 's/.*TS ([0-9.]+) kbit.*/\1/p' "$T/obs.log" | head -1)
python3 test/tscheck.py "$T/air.ts" "$(python3 -c "print($BR*1000)")" || true
