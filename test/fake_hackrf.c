/* A libhackrf that simulates a HackRF One, for test/run-hackrf-sim.sh. It writes the
 * samples to $FAKE_HACKRF/air.s8 at the right speed and the commands, with the time,
 * to $FAKE_HACKRF/commands.log.
 * FAKE_HACKRF_FAULT: jam (no samples until a reset), dead (commands fail),
 * stall (samples stop after 5 s), absent */
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct { void *device; uint8_t *buffer; int buffer_length, valid_length; void *rx_ctx, *tx_ctx; } transfer;
static FILE *log_file, *air;
static int (*callback)(transfer *);
static void *context;
static double rate = 1e7;
static volatile bool run;
static bool jammed;
static pthread_t thread;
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
	const char *f = getenv("FAKE_HACKRF_FAULT");
	return f && !strcmp(f, n);
}
static int command(const char *name, double v)
{
	note("%s %.0f", name, v);
	return fault("dead") ? -1000 : 0;
}
static void *stream(void *u)
{
	static uint8_t b[262144];
	transfer t = {&device, b, sizeof(b), sizeof(b), NULL, context};
	const double t0 = now();
	double done = 0;
	bool signal = false;
	(void)u;
	for (int n = 0; run; n++) {
		if (n >= 4 && (jammed || (fault("stall") && now() - t0 > 5))) {
			usleep(10000);
			continue;
		}
		if (callback(&t))
			break;
		for (size_t i = 0; !signal && i < sizeof(b); i++)
			if (b[i]) {
				signal = true;
				note("first signal %zu", (size_t)done + i);
			}
		if (signal)
			fwrite(b, 1, sizeof(b), air);
		done += sizeof(b) / 2;
		while (run && now() - t0 < done / rate - 4 * 131072 / rate)
			usleep(1000);
	}
	return NULL;
}
int hackrf_init(void)
{
	char p[1000];
	const char *d = getenv("FAKE_HACKRF");
	static bool first = true;
	snprintf(p, sizeof(p), "%s/commands.log", d);
	log_file = fopen(p, first ? "w" : "a");
	snprintf(p, sizeof(p), "%s/air.s8", d);
	air = fopen(p, first ? "wb" : "ab");
	if (first)
		jammed = fault("jam");
	first = false;
	return 0;
}
int hackrf_exit(void) { fclose(log_file); fclose(air); return 0; }
const char *hackrf_library_release(void) { return "simulated"; }
const char *hackrf_error_name(int e) { return e == -5 ? "HackRF not found" : "USB error"; }
int hackrf_open_by_serial(const char *s, void **d) { note("open %s", s ? s : "first"); if (fault("absent")) return -5; *d = &device; return 0; }
int hackrf_stop_tx(void *d) { (void)d; if (!run) return -9999; note("stop_tx"); run = false; pthread_join(thread, NULL); return 0; }
int hackrf_close(void *d) { hackrf_stop_tx(d); note("close"); return 0; }
int hackrf_reset(void *d) { (void)d; note("reset"); jammed = false; return 0; }
int hackrf_version_string_read(void *d, char *s, uint8_t n) { (void)d; snprintf(s, n, "simulated"); return 0; }
int hackrf_board_partid_serialno_read(void *d, uint32_t *v) { (void)d; for (int i = 0; i < 6; i++) v[i] = (uint32_t)i; return 0; }
int hackrf_set_freq(void *d, uint64_t v) { (void)d; return command("freq", (double)v); }
int hackrf_set_sample_rate(void *d, double v) { (void)d; rate = v; return command("rate", v); }
int hackrf_set_baseband_filter_bandwidth(void *d, uint32_t v) { (void)d; return command("filter", v); }
int hackrf_set_amp_enable(void *d, uint8_t v) { (void)d; return command("amp", v); }
int hackrf_set_antenna_enable(void *d, uint8_t v) { (void)d; return command("antenna_power", v); }
int hackrf_set_txvga_gain(void *d, uint32_t v) { (void)d; return command("vga", v); }
int hackrf_is_streaming(void *d) { (void)d; return run ? 1 : -1003; }
int hackrf_get_m0_state(void *d, void *s) { (void)d; memset(s, 0, 40); return 0; }
int hackrf_start_tx(void *d, int (*cb)(transfer *), void *ctx)
{
	(void)d;
	note("start_tx");
	callback = cb;
	context = ctx;
	run = true;
	return pthread_create(&thread, NULL, stream, NULL);
}
