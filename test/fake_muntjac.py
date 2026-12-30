"""A simulated Muntjac on a pseudo-terminal, for test/run-radio-sim.sh:  fake_muntjac.py <folder> [fault]
It knows only what was read in G4EWJ's driver (1v0u) and in the machine code of firmware 1v0p.
<folder>/port is a link to the terminal. commands.log gets what happens, with the time, and at
the end air.iq16 the transmitted symbols with the pulse shaping of the Muntjac, 4 samples each.
Fault: absent (never answers), pll (an error at the start), underflow (loses its buffer after
5 s), fast, slow (its clock, by 8 %), unplug (after 5 s), stuck (on the air when found)"""
import os, pty, select, signal, struct, sys, time, tty
import numpy as np

folder, fault = sys.argv[1], (sys.argv[2:] + [""])[0]
master, slave = pty.openpty()
tty.setraw(slave)
os.set_blocking(master, False)
os.symlink(os.ttyname(slave), folder + "/port")
log = open(folder + "/commands.log", "w")
clock = {"fast": 1.08, "slow": 0.92}.get(fault, 1.0)
SIZE = 163840

def note(t):
    log.write("%.3f %s\n" % (time.monotonic(), t)); log.flush()

def say(t, quiet=False):
    if not quiet: note("says " + t.replace("(", "").replace(")", ""))
    try: os.write(master, ("[Muntjac4-1v0p:E4600000000000AA %s]\r\n" % t).encode())
    except OSError: pass

state = "on" if fault == "stuck" else "idle"  # idle, buffering, on, holdoff
settings = None; last_sequence = None; settings_at = time.monotonic(); last_usb = 0
data = bytearray(); frame = None
queue = []      # [symbols, bytes] not yet on the air
held = 0.0      # symbols in the queue
air = []; powers = []; low = False; began = 0; tick = time.monotonic(); on_since = 0

def stop(error=None):
    global state, queue, held, frame, settings
    if error: note("fault " + error); os.write(master, ("[Muntjac4-1v0p:E4600000000000AA *%s*]\r\n" % error).encode())
    note("off")
    queue, held, frame, settings = [], 0.0, None, None
    state = "holdoff" if error else "idle"

def unpack(b):
    """The bytes of a frame, escapes included, as symbol numbers"""
    psk8 = settings["psk8"]
    out = bytearray(); half = None; i = 0
    while True:
        j = b.find(0x5c, i)
        if j < 0: out += b[i:]; break
        out += b[i:j]; v = b[j + 1]
        if v in (0x5c, 0x23): out.append(v)
        elif v & 15 == 0 and j + 2 == len(b) and not psk8: half = v
        else: note("ERROR bad escape %02x" % v)
        i = j + 2
    a = np.frombuffer(bytes(out), np.uint8)
    s = np.stack([a >> 4, a & 15] if psk8 else [a >> 6, a >> 4 & 3, a >> 2 & 3, a & 3], 1).ravel()
    return np.append(s, [half >> 6, half >> 4 & 3]).astype(np.uint8) if half is not None else s

def record(kind, r):
    global state, settings, last_sequence, settings_at, frame, held, began
    if r[-8:-4] != b"MJAC": note("ERROR magic"); return stop("MAGIC_MARKER")
    if kind == 0x86:
        on = int(state == "on"); return say("(STATUS,%d,0,99,99,99,99)" % on)
    if state == "holdoff": return
    if kind == 0x88: frame = bytearray(); return
    if kind == 0x89:
        if frame is None or settings is None: return
        s = unpack(frame); queue.append(s); held += len(s); frame = None
        lengths.add(len(s)); return
    if kind != 2: return
    fixed, seq = r[:40], struct.unpack_from("<I", r, 44)[0]
    if seq == last_sequence: return stop("RECORD_SEQUENCE")
    last_sequence = seq; settings_at = time.monotonic()
    low_on, high_on = r[6] == 0xc5, r[7] == 0xc5; band = int(high_on)
    if not (low_on or high_on):
        note("power %d, off" % max(r[42], r[43]))
        if state != "idle": stop()
        return say("(NORMAL_STOP)")
    new = dict(fixed=fixed, rate=struct.unpack_from("<i", r, 8)[0], freq=struct.unpack_from("<II", r, 12)[band], short=r[31],
               psk8=r[32], fec=r[33], pilots=r[34], power=r[42 + band], leak=(r[52 + band], r[54 + band]))
    if new["leak"] != (settings or {}).get("leak"): note("leak %d %d" % new["leak"])
    if settings is None or settings["fixed"] != fixed:
        note("band %d freq %d rate %d short %d psk8 %d fec %d pilots %d" % (band, new["freq"], new["rate"], new["short"], new["psk8"], new["fec"], new["pilots"]))
        note("power %d" % new["power"])
        state = "buffering"; began = time.monotonic(); say("(NEW_SETTINGS)")
    elif settings["power"] != new["power"]: note("power %d" % new["power"])
    settings = new

lengths = set()
def parse():
    """Takes complete pieces from data"""
    global data
    i = 0
    while i < len(data):
        j = data.find(0x5c, i)
        end = len(data) if j < 0 else j
        if frame is not None and end > i: frame.extend(data[i:end])
        i = end
        if j < 0: break
        if len(data) - j < 2: break
        k = data[j + 1]
        if k == 2 or k & 0x80 and k in (0x81, 0x84, 0x86, 0x88, 0x89):
            # 0x80 in the low nybble 0 is half a byte, and no record has that
            n = 68 if k == 2 else 20
            if len(data) - j < n: break
            r = bytes(data[j:j + n])
            if struct.unpack_from("<H", r, 2)[0] != n - 3: note("ERROR length")
            record(k, r); i = j + n
        else:
            if frame is not None: frame.extend(data[j:j + 2])
            i = j + 2
    del data[:i]

def finish(*_):
    note("frame lengths %s" % sorted(lengths))
    if air:
        s = np.concatenate(air); psk8 = air_psk8
        turn = np.array([1, 0, 4, 5, 2, 7, 3, 6]) / 8 if psk8 else np.array([1, 7, 3, 5]) / 8
        x = np.zeros(4 * len(s), np.complex64); x[::4] = np.exp(2j * np.pi * turn)[s]
        b = 0.35; t = np.arange(-60, 61) / 4 + 1e-9
        h = (np.sin(np.pi * t * (1 - b)) + 4 * b * t * np.cos(np.pi * t * (1 + b))) / (np.pi * t * (1 - (4 * b * t) ** 2))
        n = 1 << 18; H = np.fft.fft(h, n); y = np.zeros(len(x) + n, np.complex64); step = n - len(h) + 1
        for i in range(0, len(x), step): y[i:i + n] += np.fft.ifft(np.fft.fft(x[i:i + step], n) * H)[:len(y) - i]
        y *= 9000
        np.stack([y.real, y.imag], 1).astype(np.int16).tofile(folder + "/air.iq16")
    os._exit(0)
signal.signal(signal.SIGTERM, finish)

air_psk8 = 0; start_time = time.monotonic(); lost = False
if fault == "stuck": note("on already")
while True:
    now = time.monotonic()
    waiting = sum(len(q) for q in queue) // (2 if settings and settings["psk8"] else 4) + len(data)
    if waiting < SIZE * 15 // 16 and select.select([master], [], [], 0.002)[0]:
        try: got = os.read(master, 4096)
        except OSError: got = b""
        if got and fault != "absent":
            last_usb = now
            if state != "holdoff" or b"\x5c\x86" in got: data += got; parse()
    else: time.sleep(0.001)
    now = time.monotonic(); dt, tick = now - tick, now
    if state == "holdoff" and now - last_usb > 0.499:
        state = "idle"; data.clear(); say("(HOLDOFF_EXPIRED)")
    if state in ("on", "buffering") and now - settings_at > 1: stop("SETTINGS_TIMEOUT"); continue
    if state == "buffering":
        rate = {333: 1e6 / 3}.get(settings["rate"], settings["rate"] * 1e3)
        if held >= 0.512 * rate:
            if fault == "pll": stop("PLL_LOW"); continue
            state = "on"; on_since = now; low = False; air_psk8 = settings["psk8"]
            note("buffered in %.2f s" % (now - began)); say("(TX_STARTING)")
        elif now - began > 2: stop("BUFFERING_TIMEOUT")
    elif state == "on" and settings:
        n = int(dt * rate * clock); tick -= dt - n / (rate * clock)
        held -= n
        while n > 0 and queue:
            take = queue[0][:n]; air.append(take); n -= len(take)
            if len(take) == len(queue[0]): queue.pop(0)
            else: queue[0] = queue[0][len(take):]
        if fault == "underflow" and not lost and now - on_since > 5: lost = True; queue.clear(); held = 0
        if fault == "unplug" and now - on_since > 5: note("unplugged"); os.close(slave); os.close(master); finish()
        if not queue: stop("UNDERFLOW:1"); continue
        if held < 0.0256 * rate:
            if not low: say("(BUFFER_LOW:%d)" % held)
            low = True
        else: low = False
