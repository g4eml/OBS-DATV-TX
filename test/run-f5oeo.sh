#!/bin/bash
# End-to-end test of the F5OEO PlutoDVB2 mode: real OBS -> plugin -> real MQTT
# broker (mosquitto) -> simulated firmware, which also checks the order.
#   test/run-f5oeo.sh ['{"extra":"settings"}'] [simulator options] [event]
# Event, 7 s after the start: kill (OBS crashes), hang (OBS freezes for 12 s),
#   broker (the broker restarts), or none (default).
# INST=n (1-99) runs several at once. Build first. Files in deps/run-f5oeo/n
set -e
cd "$(dirname "$0")/.."
D=$PWD/deps; I=${INST:-1}; W=$D/run-f5oeo/$I; IP=127.0.2.$I; EXTRA=${1:-"{}"}; SIM=$2; EVENT=${3:-none}
MQ=$(command -v mosquitto || echo "$D/mosquitto/usr/sbin/mosquitto")
export LD_LIBRARY_PATH=$D/mosquitto/usr/lib/x86_64-linux-gnu:$LD_LIBRARY_PATH
C=$W/config/obs-studio; rm -rf "$W/config"; mkdir -p "$C/plugins/datv-tx/bin/64bit" "$C/basic/scenes" "$C/basic/profiles/T" "$C/plugin_config/datv-tx" "$W/xdg"
chmod 700 "$W/xdg"; cp build/datv-tx.so "$C/plugins/datv-tx/bin/64bit/"
printf '[General]\nFirstRun=true\nInfoIncrement=99\nEnableAutoUpdates=false\n[Basic]\nProfile=T\nProfileDir=T\nSceneCollection=T\nSceneCollectionFile=T\nConfigOnNewProfile=false\n' > "$C/global.ini"
printf '[General]\nName=T\n[Video]\nBaseCX=1280\nBaseCY=720\nOutputCX=1280\nOutputCY=720\nFPSCommon=30\n' > "$C/basic/profiles/T/basic.ini"
cat > "$C/basic/scenes/T.json" <<J
{"name":"T","current_scene":"S","current_program_scene":"S","scene_order":[{"name":"S"}],
"sources":[{"id":"ffmpeg_source","name":"M","settings":{"local_file":"$D/media.mp4","looping":true,"hw_decode":false},"mixers":255},
{"id":"scene","name":"S","settings":{"id_counter":1,"items":[{"name":"M","id":1,"visible":true,"pos":{"x":0,"y":0},"scale":{"x":1,"y":1},"align":5}]}}]}
J
python3 - "$EXTRA" "$IP" > "$C/plugin_config/datv-tx/settings.json" <<'P'
import json, sys
s = {"callsign": "TEST", "mode": "udp", "udp_host": sys.argv[2], "video_format": "h264", "effort": 0}
s.update(json.loads(sys.argv[1])); print(json.dumps(s))
P
printf 'listener 1883 %s\nallow_anonymous true\n' "$IP" > "$W/mosquitto.conf"
BROKER=; [ "$SIM" = none ] || { "$MQ" -c "$W/mosquitto.conf" > "$W/broker.log" 2>&1 & BROKER=$!; }
sleep .5
[ "$SIM" = none ] || { python3 test/fake_f5oeo.py "$IP" "$W/air.ts" $SIM > "$W/pluto.log" 2>&1 & PLUTO=$!; }
trap 'kill $BROKER $PLUTO 2>/dev/null || true' EXIT
export DBUS_SESSION_BUS_ADDRESS=disabled: XDG_CONFIG_HOME=$W/config XDG_RUNTIME_DIR=$W/xdg LIBGL_ALWAYS_SOFTWARE=1 DATV_TX_AUTOSTART=1
xvfb-run -a -s "-screen 0 1280x800x24" obs --multi > "$W/obs.log" 2>&1 & X=$!
for i in $(seq 60); do grep -qE 'Pluto set to|Not transmitting|\[datv-tx\] (No F5|The |Lost)' "$W/obs.log" && break; sleep .5; done
O=$(pgrep -f -P $X "^obs --multi" || pgrep -P $X -x obs)
sleep 7
case $EVENT in
  kill) kill -9 $O;;
  hang) kill -STOP $O; sleep 12; kill -CONT $O; sleep 3;;
  broker) kill -9 $BROKER; sleep .7; "$MQ" -c "$W/mosquitto.conf" >> "$W/broker.log" 2>&1 & BROKER=$!; sleep 8;;
  *) sleep 5;;
esac
kill -INT $O 2>/dev/null || true
for i in $(seq 24); do kill -0 $O 2>/dev/null || break; sleep .5; done
kill -0 $O 2>/dev/null && { echo "FAIL: OBS did not exit"; kill -9 $O; }
sleep 1; grep -E '\[datv-tx\]|leaks' "$W/obs.log" | grep -v 'Profile '
[ "$SIM" = none ] && exit 0; kill $PLUTO; wait $PLUTO || true; cat "$W/pluto.log"
BR=$(sed -nE 's/.*TS ([0-9.]+) kbit.*/\1/p' "$W/obs.log" | head -1)
[ -s "$W/air.ts" ] && python3 test/tscheck.py "$W/air.ts" "$(python3 -c "print($BR*1000)")"
