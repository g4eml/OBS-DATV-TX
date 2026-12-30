#!/bin/bash
# HackRF, LimeSDR Mini or Muntjac without the radio: real OBS -> plugin -> simulated library -> receiver.
#   test/run-radio-sim.sh hackrf|lime|muntjac ['{"extra":"settings"}'] [symbol rate in S/s] [samples per symbol] [fault]
# TAG: ending for the folder, to run several. fault: see test/fake_hackrf.c, fake_lime.c and fake_muntjac.py. With KILL=1 OBS is killed on the air. Runs beside test/run.sh, with its own files.
set -e
cd "$(dirname "$0")/.."
D=$PWD/deps; R=$1; EXTRA=${2:-"{}"}; SR=${3:-333000}; export FAKE_RADIO_FAULT=$5
case $R in hackrf) SO=libhackrf.so.0; OSR=${4:-25};; lime) SO=libLimeSuite.so.23.11-1; OSR=${4:-7};; muntjac) OSR=4; [ $SR != 333000 ] || SR=333333;; *) echo "Which radio? hackrf, lime or muntjac"; exit 1;; esac
RATE=$((SR * OSR))
T=$D/run-$R-sim$5$TAG; C=$T/config/obs-studio
[ -n "$NO_BUILD" ] || { cmake -B build > /dev/null && cmake --build build -j"$(nproc)" | tail -1; }
rm -rf "$T"; mkdir -p "$T/lib" "$T/xdg" "$C/plugins/datv-tx/bin/64bit" "$C/basic/scenes" "$C/basic/profiles/T" "$C/plugin_config/datv-tx"
chmod 700 "$T/xdg"; cp build/datv-tx.so "$C/plugins/datv-tx/bin/64bit/"
if [ $R = muntjac ]; then
  # Carrier values for the simulated one, in the format of the Portsdown files
  mkdir -p "$C/plugins/datv-tx/data/muntjac"; printf '#[E4600000000000AA]# \r\n440  00 24 29 \r\n440  12 18 25 \r\n2400  00 11 12 \r\n' > "$C/plugins/datv-tx/data/muntjac/E4600000000000AA.mjo"
  python3 test/fake_muntjac.py "$T" "$FAKE_RADIO_FAULT" & SIM=$!
  trap 'kill $SIM 2>/dev/null || true' EXIT
  for i in $(seq 50); do [ -e "$T/port" ] && break; sleep 0.1; done
  EXTRA=$(python3 -c 'import json, sys; print(json.dumps({"muntjac_port": sys.argv[2], "rolloff": 35, **json.loads(sys.argv[1])}))' "$EXTRA" "$(readlink "$T/port")")
else
  gcc -O2 -fPIC -shared test/fake_$R.c -o "$T/lib/$SO" -lpthread
fi
[ -f "$D/media.mp4" ] || ffmpeg -v error -f lavfi -i testsrc2=s=1280x720:r=30 -f lavfi -i sine=1000:r=48000 -t 20 -c:v libx264 -preset ultrafast -c:a aac -shortest "$D/media.mp4"
printf '[General]\nFirstRun=true\nInfoIncrement=99\nEnableAutoUpdates=false\n[Basic]\nProfile=T\nProfileDir=T\nSceneCollection=T\nSceneCollectionFile=T\nConfigOnNewProfile=false\n' > "$C/global.ini"
printf '[General]\nName=T\n[Video]\nBaseCX=1280\nBaseCY=720\nOutputCX=1280\nOutputCY=720\nFPSCommon=30\n' > "$C/basic/profiles/T/basic.ini"
cat > "$C/basic/scenes/T.json" <<J
{"name":"T","current_scene":"S","current_program_scene":"S","scene_order":[{"name":"S"}],
"sources":[{"id":"ffmpeg_source","name":"M","settings":{"local_file":"$D/media.mp4","looping":true,"hw_decode":false},"mixers":255},
{"id":"scene","name":"S","settings":{"id_counter":1,"items":[{"name":"M","id":1,"visible":true,"pos":{"x":0,"y":0},"scale":{"x":1,"y":1},"align":5}]}}]}
J
python3 -c '
import json, sys
s = {"callsign": "TEST", "mode": sys.argv[3], "channel": 0, "freq_mhz": 437, "effort": 0, "symbol_rate_ks": int(sys.argv[2]) // 1000}
s.update(json.loads(sys.argv[1])); print(json.dumps(s))' "$EXTRA" "$SR" "$R" > "$C/plugin_config/datv-tx/settings.json"
export FAKE_RADIO=$T LD_LIBRARY_PATH=$T/lib DBUS_SESSION_BUS_ADDRESS=disabled: XDG_CONFIG_HOME=$T/config XDG_RUNTIME_DIR=$T/xdg LIBGL_ALWAYS_SOFTWARE=1 DATV_TX_AUTOSTART=1
xvfb-run -a -s "-screen 0 1600x1200x24" bash -c "obs --multi > '$T/obs.log' 2>&1 & O=\$!
  for i in \$(seq 60); do grep -qE 'per symbol|Not transmitting|datv-tx. (No |The |There |Cannot |Lost)' '$T/obs.log' && break; sleep 0.5; done; sleep ${RUN_SECONDS:-12}
  [ -z '$SHOT' ] || ffmpeg -v error -y -f x11grab -video_size 1600x1200 -i \$DISPLAY -frames:v 1 '$SHOT'; [ -z '$KILL' ] || { kill -9 \$O; sleep 3; exit 0; }; kill -INT \$O
  for i in \$(seq 12); do kill -0 \$O 2>/dev/null || exit 0; sleep 1; done; echo 'FAIL: OBS did not exit'; kill -9 \$O"
grep -E '\[datv-tx\]|leaks' "$T/obs.log"
case $R in hackrf) echo "Commands (vga 0 and amp 0 must be first and last; vga up only after the first signal):";;
  lime) echo "Commands (loss 31 before the transmitter goes on and first at the end; gpio 01 and less loss only after the first signal, except to calibrate):";;
  muntjac) echo "Commands (power 0 until TX_STARTING, and power 0 before off):"; sleep 1; kill -TERM $SIM 2>/dev/null || true; wait $SIM || true;; esac
cut -d' ' -f2- "$T/commands.log" | tr '\n' ',' ; echo
AIR=$(ls "$T"/air.s8 "$T"/air.iq16 2>/dev/null || true)
[ -s "$AIR" ] || exit 0
RX=$(python3 -c 'import json, sys
s = json.loads(sys.argv[1])
print("--standard DVB-S --viterbi --roll-off 0.35 --cr " + s.get("fec", "2/3") if s.get("standard") == "DVB-S"
      else "--standard DVB-S2 --ldpc-bf 100 --roll-off %.2f" % (s.get("rolloff", 20) / 100))' "$EXTRA")
# Thinned to about 4 samples per symbol after a filter, for speed
python3 - "$AIR" "$T/air.iq" "$OSR" <<'P'
import sys, numpy as np
n = max(1, next(d for d in range(int(sys.argv[3]) // 4 or 1, 0, -1) if int(sys.argv[3]) % d == 0))
d = np.fromfile(sys.argv[1], np.int8).astype(np.float32) * 200 if sys.argv[1].endswith("s8") else np.fromfile(sys.argv[1], np.int16).astype(np.float32) * .8
d = d[:len(d) // (2 * n) * 2 * n].reshape(-1, n, 2)
d.mean(1).astype(np.int16).tofile(sys.argv[2])
open(sys.argv[2] + ".n", "w").write(str(n))
P
"$D/leandvb" --s16 -f $((RATE / $(cat "$T/air.iq.n"))) --sr $SR $RX --sampler rrc < "$T/air.iq" > "$T/air.ts" 2> "$T/rx.log" || true
python3 test/tscheck.py "$T/air.ts" "$(sed -nE 's/.*TS ([0-9.]+) kbit.*/\1/p' "$T/obs.log" | head -1 | awk '{print $1*1000}')"
