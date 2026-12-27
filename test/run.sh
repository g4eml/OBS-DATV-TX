#!/bin/bash
# End-to-end test: real OBS -> plugin -> emulated Pluto -> DVB-S / DVB-S2 receiver.
#   test/run.sh ['{"extra":"settings"}'] [symbol rate in S/s] [samples per symbol]
# Uses its own OBS configuration in deps/obs-config, never the user's.
set -e
cd "$(dirname "$0")/.."
D=$PWD/deps; T=$D/run; EXTRA=${1:-"{}"}; SR=${2:-333000}; OSR=${3:-7}; RATE=$((SR * OSR))
cmake -B build > /dev/null && cmake --build build -j"$(nproc)" | tail -1
C=$D/obs-config/obs-studio
mkdir -p "$T" "$C/plugins/datv-tx/bin/64bit" "$C/basic/scenes" "$C/basic/profiles/T" "$C/plugin_config/datv-tx" "$D/xdg"
chmod 700 "$D/xdg"; cp build/datv-tx.so "$C/plugins/datv-tx/bin/64bit/"
[ -f "$D/media.mp4" ] || ffmpeg -v error -f lavfi -i testsrc2=s=1280x720:r=30 -f lavfi -i sine=1000:r=48000 -t 20 -c:v libx264 -preset ultrafast -c:a aac -shortest "$D/media.mp4"
printf '[General]\nFirstRun=true\nInfoIncrement=99\nEnableAutoUpdates=false\n[Basic]\nProfile=T\nProfileDir=T\nSceneCollection=T\nSceneCollectionFile=T\nConfigOnNewProfile=false\n' > "$C/global.ini"
printf '[General]\nName=T\n[Video]\nBaseCX=1280\nBaseCY=720\nOutputCX=1280\nOutputCY=720\nFPSCommon=30\n' > "$C/basic/profiles/T/basic.ini"
cat > "$C/basic/scenes/T.json" <<J
{"name":"T","current_scene":"S","current_program_scene":"S","scene_order":[{"name":"S"}],
"sources":[{"id":"ffmpeg_source","name":"M","settings":{"local_file":"$D/media.mp4","looping":true,"hw_decode":false},"mixers":255},
{"id":"scene","name":"S","settings":{"id_counter":1,"items":[{"name":"M","id":1,"visible":true,"pos":{"x":0,"y":0},"scale":{"x":1,"y":1},"align":5}]}}]}
J
# The profile keeps the settings of the previous run, and those would win
rm -f "$C/basic/profiles/T/datv-tx.json" "$C/basic/profiles/T/datv-tx.json.bak"
python3 - "$EXTRA" > "$C/plugin_config/datv-tx/settings.json" <<'P'
import json, sys
s = {"callsign": "TEST", "mode": "pluto", "uri": "ip:127.0.0.1", "effort": 0}
s.update(json.loads(sys.argv[1])); print(json.dumps(s))
P
: > "$T/dac.bin"
"$D/iio-emu/b/iio-emu" generic "$D/pluto.xml" "iio:device2@$T/dac.bin" -p 30999 > "$T/emu.log" 2>&1 & EMU=$!
python3 test/rate_proxy.py $RATE "$T/commands.log" & PROXY=$!
trap 'kill $EMU $PROXY 2>/dev/null || true' EXIT
sleep 1
# No session bus: OBS would wait 25 s for a desktop portal that is not there
export DBUS_SESSION_BUS_ADDRESS=disabled: XDG_CONFIG_HOME=$D/obs-config XDG_RUNTIME_DIR=$D/xdg LIBGL_ALWAYS_SOFTWARE=1 DATV_TX_AUTOSTART=1
xvfb-run -a -s "-screen 0 1600x1200x24" bash -c "obs --multi > '$T/obs.log' 2>&1 & O=\$!
  for i in \$(seq 60); do grep -qE 'Pluto at|Writing|Sending|Not transmitting' '$T/obs.log' && break; sleep 1; done; sleep 20; kill -INT \$O
  for i in \$(seq 12); do kill -0 \$O 2>/dev/null || exit 0; sleep 1; done; echo 'FAIL: OBS did not exit'; kill -9 \$O"
grep -E '\[datv-tx\]|leaks' "$T/obs.log"
echo "Attenuator writes, in order (must start and end at -89.75):"; grep -A1 hardwaregain "$T/commands.log" | grep "= "
RX=$(python3 -c 'import json, sys
s = json.loads(sys.argv[1])
print("--standard DVB-S --viterbi --roll-off 0.35 --cr " + s.get("fec", "2/3") if s.get("standard") == "DVB-S"
      else "--standard DVB-S2 --ldpc-bf 100 --roll-off %.2f" % (s.get("rolloff", 20) / 100))' "$EXTRA")
"$D/leandvb" --s16 -f $RATE --sr $SR $RX --sampler rrc < "$T/dac.bin" > "$T/air.ts" 2> "$T/rx.log" || true
BR=$(sed -nE 's/.*TS ([0-9.]+) kbit.*/\1/p' "$T/obs.log" | head -1)
python3 test/tscheck.py "$T/air.ts" "$(python3 -c "print($BR*1000)")"
