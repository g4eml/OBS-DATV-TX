/* Prints whether a Pluto is silent: pluto_state uri. Reads only. */
#include <iio.h>
#include <stdio.h>
int main(int c, char **v)
{
	struct iio_context *ctx = c > 1 ? iio_create_context_from_uri(v[1]) : NULL;
	struct iio_device *phy = ctx ? iio_context_find_device(ctx, "ad9361-phy") : NULL;
	if (!phy)
		return fprintf(stderr, "no Pluto\n"), 1;
	long long down = -1, rate = 0;
	double level = 0;
	uint32_t gpo = 0;
	iio_channel_attr_read_longlong(iio_device_find_channel(phy, "altvoltage1", true), "powerdown", &down);
	iio_channel_attr_read_double(iio_device_find_channel(phy, "voltage0", true), "hardwaregain", &level);
	iio_channel_attr_read_longlong(iio_device_find_channel(phy, "voltage0", true), "sampling_frequency", &rate);
	iio_device_reg_read(phy, 0x27, &gpo);
	printf("Pluto: %.2f dB, LO %s, PTT %s, %lld S/s\n", level, down == 1 ? "off" : "ON", gpo & 0x10 ? "ON" : "off", rate);
	iio_context_destroy(ctx);
	return !(down == 1 && level < -89 && !(gpo & 0x10));
}
