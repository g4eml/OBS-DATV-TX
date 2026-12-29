"""measure.py in.iq out.iq rate symbol_rate rolloff bits_per_symbol receiver_offset
receiver_offset: how far above the signal the receiver was tuned, in Hz.
Measures a recording of a QPSK (2) or 8PSK (3) signal: spectrum, carrier error and
modulation error ratio (MER). Writes it at the level and centre leandvb wants, and a
mirrored copy, which must not decode."""
import sys
import numpy as np
fs, sr, ro = map(float, sys.argv[3:6])
order = 2 ** int(sys.argv[6])
offset = float(sys.argv[7])
d = np.fromfile(sys.argv[1], np.int16).astype(np.float32)
x = (d[::2] + 1j * d[1::2]).astype(np.complex64)
x /= np.sqrt(np.mean(np.abs(x) ** 2)) + 1e-9
db = lambda v: 10 * np.log10(max(v, 1e-9))

# Rough centre from the spectrum, matched filter, then exactly from the 4th or 8th power
N = 4096
k = len(x) // N
p = np.fft.fftshift(np.mean(np.abs(np.fft.fft(x[:k * N].reshape(k, N) * np.hanning(N))) ** 2, axis=0))
f = np.fft.fftshift(np.fft.fftfreq(N, 1 / fs))
q = p.copy()
q[abs(np.arange(N) - N // 2) < 6] = 0  # leakage
width = int(sr / fs * N)
total = np.convolve(q, np.ones(width), 'same')
centre = f[total.argmax()]


def shift(z, hz):
    return (z * np.exp(-2j * np.pi * hz / fs * np.arange(len(z)))).astype(np.complex64)


def rrc(osr, span=20):
    t = np.arange(-span * osr, span * osr + 1) / osr + 1e-6
    h = (np.sin(np.pi * t * (1 - ro)) + 4 * ro * t * np.cos(np.pi * t * (1 + ro))) / (np.pi * t * (1 - (4 * ro * t) ** 2))
    return h / np.sqrt(np.sum(h ** 2))


def matched(z):
    h = rrc(fs / sr if (fs / sr) % 1 else int(fs / sr))
    M = 1 << (len(z) + len(h)).bit_length()
    return np.fft.ifft(np.fft.fft(z, M) * np.fft.fft(h, M))[len(h) // 2:len(h) // 2 + len(z)]


osr = int(round(fs / sr))
short = x[:1 << 21]  # plenty for the MER
z = matched(shift(short, centre))
n = 1 << (min(len(z), 1 << 20).bit_length() - 1)
S = np.abs(np.fft.fft((z[:n] / np.abs(z[:n] + 1e-9)) ** order))
F = np.fft.fftfreq(n, 1 / fs)
S[abs(F) > sr * order * .02] = 0
centre += F[S.argmax()] / order
z = matched(shift(short, centre))

# Timing per block from the symbol rate line, then phase and error per block
B, mer = 256, []
for b in range(20, len(z) // (B * osr) - 20):
    s = z[b * B * osr:(b + 1) * B * osr]
    line = np.sum(np.abs(s) ** 2 * np.exp(-2j * np.pi * np.arange(len(s)) / osr))
    tau = (-np.angle(line) / (2 * np.pi) % 1) * osr
    at = tau + np.arange(B - 1) * osr
    up = np.fft.ifft(np.concatenate([(S2 := np.fft.fft(z[b * B * osr - 64:(b + 1) * B * osr + 64]))[:len(S2) // 2],
                                     np.zeros(15 * len(S2)), S2[len(S2) // 2:]])) * 16
    y = up[np.round((at + 64) * 16).astype(int)]
    rot = np.angle(np.sum((y / np.abs(y)) ** order * (1 if order == 8 else -1))) / order
    y = y * np.exp(-1j * rot)
    y /= np.mean(np.abs(y))
    off = 0 if order == 8 else np.pi / 4
    ideal = np.exp(1j * (np.round((np.angle(y) - off) * order / 2 / np.pi) * 2 * np.pi / order + off))
    mer.append(np.mean(np.abs(y - ideal) ** 2))

g = f - centre
inside = p[(abs(g) < sr * (1 - ro) / 2 * .9) & (abs(f) > 5 * fs / N)].mean()
outside = p[(abs(g) > sr * (1 + ro) / 2 * 1.15) & (abs(g) < sr * .95)].mean()
# What is left of the transmitter's carrier: a line in the middle of the signal
c = shift(x, centre)
n = 1 << (len(c).bit_length() - 1)
S = np.abs(np.fft.fft(c[:n] * np.hanning(n))) ** 2 / n / n / .375 / np.mean(np.abs(c[:n]) ** 2)
at = np.arange(-int(300 * n / fs), int(300 * n / fs) + 1)
top = at[S[at].argmax()]
line, around = S[top - 1:top + 2].sum(), 3 * np.median(S[at]) / .69
print('MER %.1f dB (worst block %.1f), %.1f dB over the noise beside it, carrier leakage %s, frequency error %.2f kHz' % (
    -db(np.mean(mer)), -db(np.max(mer)), db(inside / outside),
    '%.0f dB below the signal' % -db(line) if line > 8 * around else 'below %.0f dB' % db(8 * around), (centre + offset) / 1e3))
y = shift(x, centre) * 6000
for name, w in ((sys.argv[2], y), (sys.argv[2] + '.mirrored', y.conj())):
    o = np.empty(2 * len(w), np.float32)
    o[::2], o[1::2] = w.real, w.imag
    o.clip(-32767, 32767).astype(np.int16).tofile(name)
