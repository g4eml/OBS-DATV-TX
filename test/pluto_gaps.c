/* Watches a transmitting Pluto for gaps: pluto_gaps uri seconds
 * Reads and clears the underflow flag of its DAC core once a second, as iio_writedev does.
 * Hardly loads the USB cable, unlike a recording. */
#include <iio.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main(int c, char **v)
{
	struct iio_context *ctx = c > 2 ? iio_create_context_from_uri(v[1]) : NULL;
	struct iio_device *dac = ctx ? iio_context_find_device(ctx, "cf-ad9361-dds-core-lpc") : NULL;
	if (!dac)
		return fprintf(stderr, "no Pluto\n"), 1;
	const int n = atoi(v[2]);
	int bad = 0;
	iio_device_reg_write(dac, 0x80000088, 1);
	for (int s = 1; s <= n; s++) {
		nanosleep(&(struct timespec){1, 0}, NULL);
		uint32_t x = 0;
		if (iio_device_reg_read(dac, 0x80000088, &x) < 0)
			return fprintf(stderr, "read failed at %d s\n", s), 1;
		if (x & 1) {
			printf("%s%d", bad++ ? " " : "gaps in second ", s);
			fflush(stdout);
			iio_device_reg_write(dac, 0x80000088, 1);
		}
	}
	printf("%s%d of %d seconds with gaps\n", bad ? ": " : "", bad, n);
	iio_context_destroy(ctx);
	return 0;
}
