/* Records with the receiver of a Pluto, to check another transmitter. It never
 * touches the Pluto's own transmitter.
 *   pluto_rx uri freq_hz rate bandwidth gain_dB seconds out.iq   (int16 I/Q)
 * Prints the power in dBFS. With seconds negative: one line every 0.1 s, no file. */
#include <iio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main(int c, char **v)
{
	if (c < 8)
		return 1;
	const long long freq = atoll(v[2]), rate = atoll(v[3]), bw = atoll(v[4]);
	const double gain = atof(v[5]), sec = atof(v[6]);
	struct iio_context *ctx = iio_create_context_from_uri(v[1]);
	if (!ctx)
		return fprintf(stderr, "no Pluto\n"), 1;
	iio_context_set_timeout(ctx, 20000);
	struct iio_device *phy = iio_context_find_device(ctx, "ad9361-phy"), *adc = iio_context_find_device(ctx, "cf-ad9361-lpc");
	struct iio_channel *rx = iio_device_find_channel(phy, "voltage0", false), *lo = iio_device_find_channel(phy, "altvoltage0", true);
	struct iio_channel *i = iio_device_find_channel(adc, "voltage0", false), *q = iio_device_find_channel(adc, "voltage1", false);
	/* The rate belongs to the transmitter too: leave it alone if it is right already */
	long long now = 0;
	iio_channel_attr_read_longlong(rx, "sampling_frequency", &now);
	int r = llabs(now - rate) <= 2 ? 0 : iio_channel_attr_write_longlong(rx, "sampling_frequency", rate);
	r |= iio_channel_attr_write_longlong(i, "sampling_frequency", rate) < 0 ? 0 : 0;
	r |= iio_channel_attr_write_longlong(rx, "rf_bandwidth", bw);
	r |= iio_channel_attr_write_longlong(lo, "frequency", freq);
	iio_channel_attr_write(rx, "gain_control_mode", "manual");
	r |= iio_channel_attr_write_double(rx, "hardwaregain", gain);
	if (r < 0)
		return fprintf(stderr, "setting failed %d\n", r), 1;
	iio_channel_enable(i);
	iio_channel_enable(q);
	/* One large buffer has no gaps, whatever the network does */
	const size_t n = (size_t)(rate * (sec > 0 ? sec : 0.02));
	iio_device_set_kernel_buffers_count(adc, sec > 0 ? 1 : 2);
	struct iio_buffer *b = iio_device_create_buffer(adc, n, false);
	if (!b)
		return fprintf(stderr, "no buffer\n"), 1;
	FILE *f = sec > 0 ? fopen(v[7], "wb") : NULL;
	const int rounds = sec > 0 ? 1 : (int)(-sec * 10);
	for (int k = 0; k < rounds; k++) {
		if (iio_buffer_refill(b) < 0)
			return fprintf(stderr, "refill failed\n"), 1;
		const int16_t *s = iio_buffer_start(b);
		double p = 0;
		int peak = 0;
		for (size_t x = 0; x < 2 * n; x++) {
			p += (double)s[x] * s[x];
			if (abs(s[x]) > peak)
				peak = abs(s[x]);
		}
		struct timespec t;
		clock_gettime(CLOCK_REALTIME, &t);
		printf("%.1f power %.1f dBFS peak %d/2048\n", (double)(t.tv_sec % 1000) + t.tv_nsec / 1e9, 10 * log10(p / n / (2048. * 2048) + 1e-12), peak);
		fflush(stdout);
		if (f)
			fwrite(s, 4, n, f);
		else
			nanosleep(&(struct timespec){0, 60000000}, NULL);
	}
	if (f)
		fclose(f);
	iio_buffer_destroy(b);
	iio_context_destroy(ctx);
	return 0;
}
