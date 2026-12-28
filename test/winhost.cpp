/* Runs the Windows plugin in the OBS libraries without the OBS window, so that a
 * radio on the USB port of a Windows PC can be tested from WSL. test/run-hackrf.sh
 * builds and starts it, in deps/obs-win/bin/64bit.
 *   winhost plugin.dll plugin_data_dir settings.json seconds [crash]
 * "crash" ends the process on the air, without any clean-up. */
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>
#include <obs-module.h>
#include <util/platform.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <windows.h>

static void log_line(int level, const char *fmt, va_list a, void *)
{
	char b[4096];
	vsnprintf(b, sizeof(b), fmt, a);
	if (level <= LOG_WARNING || strstr(b, "[datv-tx]") || strstr(b, "leaks"))
		printf("%s\n", b), fflush(stdout);
}

/* A moving picture with some noise in it, and a tone of 1 kHz */
static void play(obs_source_t *src, std::atomic<bool> &end)
{
	const int w = 1280, h = 720;
	std::vector<uint32_t> px(w * h);
	std::vector<float> tone(1600);
	uint32_t rnd = 1;
	const uint64_t t0 = os_gettime_ns();
	for (uint64_t n = 0; !end; n++) {
		const uint64_t ts = t0 + n * 1000000000 / 30;
		os_sleepto_ns(ts);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				rnd = rnd * 1664525 + 1013904223;
				const uint32_t a = (x + n * 8) / 80 * 40 + y / 90 * 30 + ((rnd >> 28) & 7);
				px[y * w + x] = 0xff000000 | (a & 255) << 16 | ((a * 3) & 255) << 8 | ((a * 5) & 255);
			}
		struct obs_source_frame f = {};
		f.data[0] = (uint8_t *)px.data();
		f.linesize[0] = w * 4;
		f.width = w;
		f.height = h;
		f.format = VIDEO_FORMAT_BGRX;
		f.timestamp = ts;
		obs_source_output_video(src, &f);
		for (size_t i = 0; i < tone.size(); i++)
			tone[i] = 0.2f * (float)sin((n * 1600 + i) % 48 * 6.283185307 / 48);
		struct obs_source_audio a = {};
		a.data[0] = (uint8_t *)tone.data();
		a.frames = 1600;
		a.speakers = SPEAKERS_MONO;
		a.format = AUDIO_FORMAT_FLOAT;
		a.samples_per_sec = 48000;
		a.timestamp = ts;
		obs_source_output_audio(src, &a);
	}
}

int main(int c, char **v)
{
	if (c < 5)
		return 1;
	base_set_log_handler(log_line, nullptr);
	if (!obs_startup("en-US", nullptr, nullptr))
		return 1;
	struct obs_audio_info ai = {48000, SPEAKERS_STEREO};
	obs_reset_audio(&ai);
	struct obs_video_info vi = {};
	vi.graphics_module = "libobs-d3d11";
	vi.fps_num = 30;
	vi.fps_den = 1;
	vi.base_width = vi.output_width = 1280;
	vi.base_height = vi.output_height = 720;
	vi.output_format = VIDEO_FORMAT_NV12;
	vi.colorspace = VIDEO_CS_709;
	vi.range = VIDEO_RANGE_PARTIAL;
	vi.gpu_conversion = true;
	vi.scale_type = OBS_SCALE_BICUBIC;
	if (int r = obs_reset_video(&vi))
		return printf("no video %d\n", r), 1;
	obs_module_t *m = nullptr;
	if (int r = obs_open_module(&m, v[1], v[2]))
		return printf("plugin does not load: %d\n", r), 1;
	obs_init_module(m);
	struct obs_source_info si = {};
	si.id = "test_picture";
	si.type = OBS_SOURCE_TYPE_INPUT;
	si.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
	si.get_name = [](void *) { return "T"; };
	si.create = [](obs_data_t *, obs_source_t *src) -> void * { return src; };
	si.destroy = [](void *) {};
	obs_register_source(&si);
	obs_source_t *media = obs_source_create("test_picture", "M", nullptr, nullptr);
	obs_set_output_source(0, media);
	std::atomic<bool> end{false};
	std::thread feed([&] { play(media, end); });

	obs_data_t *s = obs_data_create_from_json_file(v[3]);
	obs_output_t *o = obs_output_create("datv_tx_output", "T", s, nullptr);
	bool ok = obs_output_start(o);
	const double seconds = atof(v[4]);
	for (int t = 0; ok && t < seconds * 10; t++) {
		Sleep(100);
		if (t == 20 && !obs_output_active(o))
			break;
	}
	if (const char *e = obs_output_get_last_error(o))
		printf("last error: %s\n", e);
	if (!strcmp(v[c - 1], "crash")) {
		printf("crash\n"), fflush(stdout);
		TerminateProcess(GetCurrentProcess(), 9);
	}
	if (ok && obs_output_active(o))
		obs_output_stop(o);
	for (int t = 0; t < 50 && obs_output_active(o); t++)
		Sleep(100);
	obs_output_release(o);
	obs_data_release(s);
	end = true;
	feed.join();
	obs_set_output_source(0, nullptr);
	obs_source_release(media);
	obs_shutdown();
	printf("Number of memory leaks: %ld\n", bnum_allocs());
	return 0;
}
