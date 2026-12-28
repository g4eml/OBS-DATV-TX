#!/bin/bash
# End-to-end test of "UDP stream to another device": real OBS -> plugin -> UDP
# receiver, which checks the packets and their rate.
#   test/run-stream.sh ['{"extra":"settings"}']
# SHOT=file.png saves a picture of the screen; add DATV_TX_AUTOOPEN=1 for the window.
# INST=n (1-99) runs several at once. Build first. Files in deps/run-stream/n
set -e
cd "$(dirname "$0")/.."
D=$PWD/deps; I=${INST:-1}; W=$D/run-stream/$I; IP=127.0.3.$I; EXTRA=${1:-"{}"}
C=$W/config/obs-studio; rm -rf "$W"; mkdir -p "$C/plugins/datv-tx/bin/64bit" "$C/basic/scenes" "$C/basic/profiles/T" "$C/plugin_config/datv-tx" "$W/xdg"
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
s = {"callsign": "TEST", "mode": "stream", "stream_host": sys.argv[2], "video_format": "h264", "effort": 0}
s.update(json.loads(sys.argv[1])); print(json.dumps(s))
P
python3 - "$IP" "$W/rx.ts" > "$W/rx.log" <<'P' & RX=$!
import signal, socket, sys, time
signal.signal(signal.SIGTERM, lambda *a: sys.exit())
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((sys.argv[1], 1234))
f = open(sys.argv[2], "wb"); n = 0; first = last = 0; sizes = set()
try:
    while True:
        d = s.recv(65536); last = time.monotonic(); first = first or last
        n += len(d); sizes.add(len(d)); f.write(d)
finally:
    f.close()
    print("Received %d bytes, datagrams of %s, %.1f kbit/s" % (n, sizes, n * 8 / 1e3 / max(last - first, 1e-3)))
P
trap 'kill $RX 2>/dev/null || true' EXIT
export DBUS_SESSION_BUS_ADDRESS=disabled: XDG_CONFIG_HOME=$W/config XDG_RUNTIME_DIR=$W/xdg LIBGL_ALWAYS_SOFTWARE=1 DATV_TX_AUTOSTART=1
xvfb-run -a -s "-screen 0 1280x1400x24" obs --multi > "$W/obs.log" 2>&1 & X=$!
for i in $(seq 60); do grep -qE 'Sending|Not transmitting|\[datv-tx\] (Enter|Cannot|Too)' "$W/obs.log" && break; sleep .5; done
O=$(pgrep -f -P $X "^obs --multi" || pgrep -P $X -x obs)
sleep 15
[ -z "$SHOT" ] || DISPLAY=$(tr '\0' '\n' < /proc/$O/environ | sed -n 's/^DISPLAY=//p') XAUTHORITY=$(tr '\0' '\n' < /proc/$O/environ | sed -n 's/^XAUTHORITY=//p') \
  ffmpeg -v error -f x11grab -video_size 1280x1400 -i "$(tr '\0' '\n' < /proc/$O/environ | sed -n 's/^DISPLAY=//p')" -frames:v 1 -y "$SHOT" || true
kill -INT $O 2>/dev/null || true
for i in $(seq 24); do kill -0 $O 2>/dev/null || break; sleep .5; done
kill -0 $O 2>/dev/null && { echo "FAIL: OBS did not exit"; kill -9 $O; }
grep -E '\[datv-tx\]|leaks' "$W/obs.log" | grep -v 'Profile '
kill $RX; wait $RX || true; cat "$W/rx.log"
[ -s "$W/rx.ts" ] || exit 0
BR=$(sed -nE 's/.*TS ([0-9.]+) kbit.*/\1/p' "$W/obs.log" | head -1)
python3 test/tscheck.py "$W/rx.ts" "$(python3 -c "print($BR*1000)")"
ffprobe -v error -show_entries stream=codec_name,width,height,sample_rate -show_entries program_tags -of compact "$W/rx.ts"
