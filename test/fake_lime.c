/* A LimeSuite that simulates a LimeSDR Mini, for test/run-radio-sim.sh. It writes the
 * samples to $FAKE_RADIO/air.iq16 at the right speed and the commands, with the time,
 * to $FAKE_RADIO/commands.log. As with the real one at some frequencies, calibration
 * fails when the pad has too much loss.
 * FAKE_RADIO_FAULT: nocal (calibration always fails), driver (cannot be opened),
 * stall (samples stop after 5 s), absent */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct { size_t handle; bool is_tx; uint32_t channel, fifo_size; float t; int data, link; } stream;
typedef struct { bool active; uint32_t filled, size, underrun, overrun, dropped; double rate, link; uint64_t ts; } status;
typedef struct { char name[32], exp[32], fw[16], hw[16], proto[16]; uint64_t serial; char gw[16], board[32]; } info;
static FILE *log_file, *air;
static void (*handler)(int, const char *);
static uint16_t reg[65536];
static double rate, t0, sent;
static bool on, running, signal_seen;
static int device;

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}
static void note(const char *f, ...)
{
	va_list a;
	va_start(a, f);
	fprintf(log_file, "%.3f ", now());
	vfprintf(log_file, f, a);
	fputc('\n', log_file);
	fflush(log_file);
	va_end(a);
}
static bool fault(const char *n)
{
	const char *f = getenv("FAKE_RADIO_FAULT");
	return f && !strcmp(f, n);
}
static void say(const char *m) { if (handler) handler(1, m); }
static int loss(void) { return reg[0x101] >> 1 & 31; }

const char *LMS_GetLibraryVersion(void) { return "simulated"; }
void LMS_RegisterLogHandler(void (*h)(int, const char *)) { handler = h; }
int LMS_GetDeviceList(char (*l)[256])
{
	if (!log_file) {
		char p[1000];
		snprintf(p, sizeof(p), "%s/commands.log", getenv("FAKE_RADIO"));
		log_file = fopen(p, "w");
		snprintf(p, sizeof(p), "%s/air.iq16", getenv("FAKE_RADIO"));
		air = fopen(p, "wb");
	}
	if (fault("driver"))
		say("LimeSDR Mini cannot be opened: LIBUSB_ERROR_NOT_SUPPORTED");
	if (fault("driver") || fault("absent"))
		return 0;
	strcpy(l[0], "LimeSDR-USB, media=USB 3.0, module=FX3, addr=1d50:6108, serial=0009");
	strcpy(l[1], "LimeSDR Mini, media=USB 3.0, module=FT601, addr=24607:1027, serial=1D00000000AB");
	return 2;
}
int LMS_Open(void **d, const char *i, void *a) { (void)a; note("open %s", strstr(i, "serial")); *d = &device; on = true; return 0; }
int LMS_Close(void *d) { (void)d; note("close"); fflush(air); return 0; }
int LMS_Init(void *d) { (void)d; note("init"); reg[0x101] = 0x7800; reg[0x108] = 0x098c; reg[0x20] = 0xfffd; on = false; return 0; }
int LMS_EnableChannel(void *d, bool tx, size_t c, bool e) { (void)d; (void)tx; (void)c; note("transmitter %s", e ? "ON" : "off"); on = e; return 0; }
int LMS_SetSampleRate(void *d, double r, size_t o) { (void)d; (void)o; note("rate %.0f", r); rate = r; return 0; }
int LMS_SetLOFrequency(void *d, bool tx, size_t c, double f) { (void)d; (void)tx; (void)c; note("freq %.0f", f); return 0; }
int LMS_SetAntenna(void *d, bool tx, size_t c, size_t p) { (void)d; (void)tx; (void)c; note("path %zu", p); return 0; }
int LMS_SetLPFBW(void *d, bool tx, size_t c, double b) { (void)d; (void)tx; (void)c; note("filter %.0f", b); return 0; }
int LMS_Calibrate(void *d, bool tx, size_t c, double b, unsigned f)
{
	(void)d; (void)tx; (void)c; (void)b; (void)f;
	const bool ok = on && loss() <= 26 && !fault("nocal");
	note("calibrate %s", ok ? "ok" : "failed");
	if (!ok)
		say("Tx Calibration: MCU error 5 (Loopback signal weak)");
	return ok ? 0 : 22;
}
int LMS_ReadLMSReg(void *d, uint32_t a, uint16_t *v) { (void)d; *v = reg[a]; return 0; }
int LMS_WriteLMSReg(void *d, uint32_t a, uint16_t v)
{
	(void)d;
	reg[a] = v;
	if (a == 0x101)
		note("loss %d%s", loss(), (v >> 6 & 31) == loss() ? "" : " (parts differ)");
	else
		note("register %04x %04x", a, v);
	return 0;
}
int LMS_GPIODirWrite(void *d, const uint8_t *b, size_t n) { (void)d; (void)n; note("gpio direction %02x", *b); return 0; }
int LMS_GPIOWrite(void *d, const uint8_t *b, size_t n) { (void)d; (void)n; note("gpio %02x", *b); return 0; }
const info *LMS_GetDeviceInfo(void *d) { static info i = {"LimeSDR-Mini", "", "0", "0", "1", 0xab, "0.0", ""}; (void)d; return &i; }
int LMS_SetupStream(void *d, stream *s) { (void)d; s->handle = 1; return 0; }
int LMS_DestroyStream(void *d, stream *s) { (void)d; s->handle = 0; return 0; }
int LMS_StartStream(stream *s) { (void)s; note("start stream"); running = true; sent = 0; return 0; }
int LMS_StopStream(stream *s) { (void)s; note("stop stream"); running = false; return 0; }
static double filled(void)
{
	const double left = sent - (now() - t0) * rate;
	if (left < 0) /* ran dry */
		t0 = now() - sent / rate;
	return left < 0 ? 0 : left;
}
int LMS_GetStreamStatus(stream *s, status *t) { memset(t, 0, sizeof(*t)); t->active = running; t->filled = (uint32_t)filled(); t->size = s->fifo_size; return 0; }
int LMS_SendStream(stream *s, const void *iq, size_t n, const void *meta, unsigned timeout)
{
	static double first;
	(void)meta;
	if (!sent)
		first = t0 = now();
	if (fault("stall") && now() - first > 5) {
		usleep(timeout * 1000);
		return 0;
	}
	while (filled() + n > s->fifo_size)
		usleep(1000);
	for (size_t i = 0; !signal_seen && i < 2 * n; i++)
		if (((const int16_t *)iq)[i]) {
			signal_seen = true;
			note("first signal");
		}
	fwrite(iq, 4, n, air);
	sent += n;
	return (int)n;
}
