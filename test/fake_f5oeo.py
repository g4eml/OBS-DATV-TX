# Simulates the MQTT side of the F5OEO PlutoDVB2 firmware (written after the
# source of release 0.5.16.7) and checks the plugin's use of the transmitter.
#   fake_f5oeo.py broker_address ts_file [--call=X] [--fault=F] [--fw=tezuka]
# --fw=tezuka: the Tezuka firmware (pluto-ori-ps, branch tezukadvb, d76565f). There
# "mute 1" also pauses the modulator while its queue goes on filling, and the
# firmware mutes itself when it leaves "pass". It also stores the callsign another way.
#         noflash  Tezuka repeats a new callsign, but does not store it
# Faults: nomode   the modulator never starts
#         drop     it falls back to "pass" 4 s after the transmitter goes on
#         stall    the modulator stops 1.5 s after each of its first two starts
#         stuck    "mute 1" is ignored once the transmitter is on
#         silent   nothing is reported (no such firmware)
import socket, struct, sys, threading, time, signal
opt = dict(a[2:].split('=', 1) for a in sys.argv[3:])
CALL, FAULT, HOST = opt.get('call', 'TEST'), opt.get('fault', ''), sys.argv[1]
TEZUKA = opt.get('fw') == 'tezuka'
f32 = lambda x: struct.unpack('f', struct.pack('f', float(x)))[0]
T0 = time.monotonic()
problems, wrote = [], open(sys.argv[2], 'wb')
st = {'tx/gain': '-10.000000', 'tx/mute': '0', 'tx/frequency': '2400000000', 'tx/stream/mode': 'pass', 'tx/stream/run': '1',
      'tx/dvbs2/fec': '1/2', 'tx/dvbs2/constel': 'qpsk', 'tx/dvbs2/frame': 'long', 'tx/dvbs2/pilots': '0', 'tx/dvbs2/sr': '0',
      'tx/dvbs2/fecmode': 'variable', 'tx/dvbs2/gainvariable': '1', 'tx/dvbs2/firfilter': '0', 'tx/dvbs2/digitalgain': '0',
      'tx/dvbs2/tssourcemode': '0', 'tx/dvbs2/tssourceaddress': '230.10.0.1:1234', 'tx/finalsr': '0'}
FEC = '1/4 1/3 2/5 1/2 3/5 2/3 3/4 4/5 5/6 8/9 9/10'.split()
starts, stall_at = 0, 0
queue, queue_t, purges = 0.0, time.monotonic(), 0 # packets waiting for the modulator
lock, packets, keyed_at, ours, sock = threading.RLock(), 0, None, False, None

def log(*a): print('%7.2f' % (time.monotonic() - T0), *a, flush=True)
def bad(s): problems.append(s); log('PROBLEM', s)
def s16(b): return struct.pack('>H', len(b)) + b
def pkt(t, b):
    n, h = len(b), bytes([t])
    while True:
        h += bytes([n & 127 | (128 if n > 127 else 0)]); n >>= 7
        if not n: return h + b
def send(t, b):
    with lock: m.sendall(pkt(t, b))
def pub(k, v, root='dt'): send(0x30, s16(('%s/pluto/%s/%s' % (root, CALL, k)).encode()) + v.encode())

def update_queue(new=0):
    # Packets waiting: it drains at the rate of the channel, only while the modulator runs
    global queue, queue_t, purges
    now = time.monotonic(); dt, queue_t = now - queue_t, now
    a, b = map(int, st['tx/dvbs2/fec'].split('/')); fec = a / b; sr = float(st['tx/dvbs2/sr'])
    if st['tx/stream/mode'] == 'dvbs': rate, frame = sr * 2 * fec / 1632, 1
    else:
        rate = sr * (3 if st['tx/dvbs2/constel'] == '8psk' else 2) * fec / 1504
        frame = (64800 if st['tx/dvbs2/frame'] == 'long' else 16200) * fec / 1504
    if st['tx/stream/run'] == '1': queue = max(0, queue - rate * dt)
    queue += new
    if queue >= 100 * frame: queue = frame; purges += 1
    return queue / rate if rate else 0 # seconds

def listen(addr):
    global sock
    ip, port = addr.split(':')
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sock.setsockopt(1, 8, 1 << 21); sock.bind((ip, int(port)))
    def rx(k):
        global packets
        while True:
            d = k.recv(2000)
            if len(d) != 1316 or any(d[i] != 0x47 for i in range(0, 1316, 188)): bad('bad UDP packet')
            if st['tx/stream/mode'].startswith('dvbs'):
                packets += 7; wrote.write(d); wrote.flush()
                with lock: update_queue(7)
    threading.Thread(target=rx, args=(sock,), daemon=True).start()

def arm_stall(): # the modulator can only stall once it is running
    global stall_at
    if FAULT == 'stall' and starts <= 2 and st['tx/stream/mode'] != 'pass' and st['tx/stream/run'] == '1' and not stall_at:
        stall_at = time.monotonic() + 1.5

def run(v):
    with lock: update_queue(); st['tx/stream/run'] = '0' if v == '0' else '1'
    arm_stall()

def command(k, v):
    global keyed_at, ours, starts, stall_at
    if not v: bad('empty payload crashes the firmware: ' + k); return
    log('cmd', k, v)
    on = st['tx/mute'] == '0'
    if on and ours and k in ('tx/frequency', 'tx/sr', 'tx/dvbs2/sr', 'tx/stream/mode'): bad(k + ' changed while transmitting')
    if k == 'tx/gain':
        if not ours and float(v) > -89: bad('first command is not full attenuation')
        ours = True; st[k] = '%f' % (round(float(v) * 4) / 4); pub(k, st[k])
    elif k == 'tx/mute':
        if v == '0':
            if float(st['tx/gain']) > -89: bad('switched on without full attenuation')
            if not packets or not st['tx/stream/mode'].startswith('dvbs'): bad('switched on without a signal')
            keyed_at = time.monotonic(); log('--- transmitter and PTT ON,', packets, 'packets received before')
            with lock: late = update_queue()
            log('    old signal waiting: %.2f s, queue purged %d times' % (late, purges))
            if late > .3 or purges: bad('goes on the air with old signal in the queue')
        elif FAULT == 'stuck' and keyed_at: return
        elif on: log('--- transmitter and PTT OFF')
        st[k] = v; pub(k, v)
        if TEZUKA: run('0' if v == '1' else '1')
    elif k == 'tx/stream/run': run(v); pub(k, st[k])
    elif k == 'tx/frequency': st[k] = '%.0f' % f32(v); pub(k, st[k])
    elif k == 'tx/sr': time.sleep(.3); st['tx/finalsr'] = '%.0f' % f32(v); pub('tx/finalsr', st['tx/finalsr'])
    elif k == 'tx/dvbs2/sr': st[k] = '%.0f' % int(v); pub('tx/sr', '%.0f' % f32(4 * int(v)), 'cmd')
    elif k == 'tx/dvbs2/fec':
        if v in FEC: st[k] = v # not reported at once
        else: bad('unknown FEC ' + v)
    elif k == 'tx/stream/mode':
        time.sleep(.1)
        if v != st[k] and not (FAULT == 'nomode' and v != 'pass'): 
            if TEZUKA and st[k] == 'pass': pub('tx/mute', '1', 'cmd')
            st[k] = v; pub(k, v); stall_at = 0
            if v != 'pass': starts += 1; arm_stall()
    elif k == 'tx/dvbs2/tssourceaddress': st[k] = v; listen(v); pub(k, v)
    elif k == 'tx/dvbs2/digitalgain' and not st['tx/stream/mode'].startswith('dvbs2'): # seen on a real Pluto+
        bad('digitalgain while the modulator is off hangs the Pluto'); finish()
    elif k in st: st[k] = v; pub(k, v)
    else: bad('unknown command ' + k)

def tezuka_command(topic, v): # api_controller.sh
    global env_call
    if topic == 'cmd/operator/callsign' and all(c.isalnum() or c in '_-' for c in v):
        state('operator/callsign', v)
        if FAULT != 'noflash': threading.Timer(.8, store, (v,)).start()
    elif topic == 'cmd/system/reboot':
        log('restarts with callsign', env_call)

def store(v):
    global env_call
    env_call = v; log('stored callsign', v)

def state(k, v): send(0x30, s16(('state/' + k).encode()) + v.encode())

env_call = CALL
def telemetry():
    while True:
        time.sleep(1)
        if FAULT == 'drop' and keyed_at and time.monotonic() - keyed_at > 4: st['tx/stream/mode'] = 'pass'
        if stall_at and time.monotonic() > stall_at:
            if st['tx/mute'] == '0': bad('the modulator stalled on the air')
            st['tx/stream/mode'] = 'pass'
        if FAULT == 'silent': continue
        try:
            pub('system/version', 'PlutoDVB2-simulated(F5OEO)')
            for k, v in list(st.items()): pub(k, v)
            if TEZUKA and int(time.monotonic()) % 2: state('main/fw_version', 'tezuka-simulated'); state('operator/callsign', env_call)
        except OSError: pass

def finish(*_):
    log('final: gain', st['tx/gain'], 'mute', st['tx/mute'], 'mode', st['tx/stream/mode'], 'packets', packets)
    if ours and st['tx/mute'] != '1': bad('left transmitting')
    print('SIMULATED PLUTO:', 'OK' if not problems else 'FAILED: ' + '; '.join(problems), flush=True)
    import os; os._exit(bool(problems))
signal.signal(signal.SIGTERM, finish)
threading.Thread(target=telemetry, daemon=True).start()
while True: # reconnects, like the firmware
    try:
        with lock: m = socket.create_connection((HOST, 1883))
        send(0x10, s16(b'MQTT') + b'\4\2\0\0' + s16(b'')); send(0x82, b'\0\1' + s16(b'cmd/#' if TEZUKA else b'cmd/pluto/#') + b'\1')
        buf = b''
        while True:
            d = m.recv(4096)
            if not d: raise OSError
            buf += d
            while len(buf) > 1:
                n = i = 0
                while True:
                    n |= (buf[1 + i] & 127) << 7 * i; i += 1
                    if not buf[i] & 128 or len(buf) <= 1 + i: break
                if len(buf) < 1 + i + n: break
                t, b, buf = buf[0], buf[1 + i:1 + i + n], buf[1 + i + n:]
                if t >> 4 != 3: continue
                l = b[0] << 8 | b[1]; topic = b[2:2 + l].decode(); b = b[2 + l:]
                if t & 6: send(0x40, b[:2]); b = b[2:]
                root = 'cmd/pluto/%s/' % CALL
                if TEZUKA and not topic.startswith('cmd/pluto/'): tezuka_command(topic, b.decode())
                elif topic == 'cmd/pluto/call': log('nothing listens to this' if TEZUKA else 'new callsign', b.decode())
                elif topic.startswith(root): command(topic[len(root):], b.decode())
    except OSError: time.sleep(.3)
