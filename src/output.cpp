/*
 * The OBS output: raw video and audio in, DVB-S or DVB-S2 on the air.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dvbs.h" /* std headers before the OBS ones */
#include "encoder.h"
#include "f5oeo.h"
#include "muntjac.h"
#include "radio.h"
#include "tsmux.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "output.h"
#include <util/platform.h>

using Clock = std::chrono::steady_clock;

void (*output_phase_changed)(bool failed) = nullptr;

static void phase_changed(bool failed = false)
{
	if (output_phase_changed)
		output_phase_changed(failed);
}

static const float IQ_RMS = 0.35f; /* leaves room for the peaks of the shaped signal */

/* A device that modulates our UDP stream (F5OEO firmware, or mode "stream"): our part
 * of the channel, the device fills the rest with null packets. The clocks of the PC
 * and the device differ, so near 100 % its queue
 * would grow until the picture breaks up. */
static const double UDP_SHARE = 0.9;

void output_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, S_CALL, "");
	obs_data_set_default_string(s, S_PROVIDER, "Amateur TV");
	obs_data_set_default_string(s, S_MODE, "pluto");
	obs_data_set_default_string(s, S_URI, "auto");
	obs_data_set_default_string(s, S_HACKRF_SERIAL, "");
	obs_data_set_default_bool(s, S_HACKRF_AMP, false);
	obs_data_set_default_string(s, S_LIME_SERIAL, "");
	obs_data_set_default_string(s, S_MUNTJAC_PORT, "");
	obs_data_set_default_double(s, S_CHANNEL, 2409.25);
	obs_data_set_default_double(s, S_FREQ, 437.0);
	obs_data_set_default_string(s, S_UPCONV, "none");
	obs_data_set_default_double(s, S_LO, 0);
	obs_data_set_default_double(s, S_GAIN, -30);
	obs_data_set_default_bool(s, S_PTT, false);
	obs_data_set_default_int(s, S_SR, 333);
	obs_data_set_default_string(s, S_STANDARD, "DVB-S2");
	obs_data_set_default_string(s, S_MODULATION, "QPSK");
	obs_data_set_default_string(s, S_FEC, "2/3");
	obs_data_set_default_bool(s, S_FRAME, false);
	obs_data_set_default_bool(s, S_PILOTS, false);
	obs_data_set_default_int(s, S_ROLLOFF, 20);
	obs_data_set_default_string(s, S_FORMAT, "h265");
	obs_data_set_default_string(s, S_CODEC, "auto");
	obs_data_set_default_string(s, S_SIZE, "1280x720");
	obs_data_set_default_int(s, S_FPS, 25);
	obs_data_set_default_int(s, S_EFFORT, 1);
	obs_data_set_default_bool(s, S_VAUTO, true);
	obs_data_set_default_int(s, S_VRATE, 300);
	obs_data_set_default_int(s, S_ARATE, 32);
	obs_data_set_default_bool(s, S_STEREO, false);
	obs_data_set_default_int(s, S_TRACK, 1);
	obs_data_set_default_int(s, S_DELAY, 1000);
	obs_data_set_default_string(s, S_HOST, "192.168.2.1");
	obs_data_set_default_int(s, S_PORT, 8282);
	obs_data_set_default_string(s, S_STREAM_HOST, "");
	obs_data_set_default_int(s, S_STREAM_PORT, 1234);
	obs_data_set_default_bool(s, S_STREAM_AUTO, true);
	obs_data_set_default_int(s, S_STREAM_RATE, 400);
}

static bool is_dvbs(obs_data_t *s)
{
	return !strcmp(obs_data_get_string(s, S_STANDARD), "DVB-S");
}

static bool is_muntjac(obs_data_t *s)
{
	return !strcmp(obs_data_get_string(s, S_MODE), "muntjac");
}

static double symbols_per_second(obs_data_t *s)
{
	const int ks = (int)obs_data_get_int(s, S_SR);
	return is_muntjac(s) ? muntjac::symbol_rate(ks) : ks * 1000.0;
}

std::string radio_limit(obs_data_t *s)
{
	if (!is_muntjac(s))
		return "";
	return muntjac::unsupported((int)obs_data_get_int(s, S_SR), is_dvbs(s), !strcmp(obs_data_get_string(s, S_MODULATION), "8PSK"));
}

static dvbs2::Config modulation(obs_data_t *s)
{
	dvbs2::Config c;
	const dvbs2::ModCod *m = dvbs2::find_modcod(obs_data_get_string(s, S_MODULATION), obs_data_get_string(s, S_FEC));
	c.modcod = m ? m->modcod : 0; /* 0 is not valid(), so it is never sent */
	c.short_frames = obs_data_get_bool(s, S_FRAME);
	c.pilots = obs_data_get_bool(s, S_PILOTS);
	c.rolloff_pct = is_muntjac(s) ? muntjac::ROLLOFF_PCT : (int)obs_data_get_int(s, S_ROLLOFF);
	return c;
}

bool stream_rate_by_hand(obs_data_t *s)
{
	return !strcmp(obs_data_get_string(s, S_MODE), "stream") && !obs_data_get_bool(s, S_STREAM_AUTO);
}

RatePlan plan_rates(obs_data_t *s)
{
	RatePlan p;
	const std::string mode = obs_data_get_string(s, S_MODE);
	const double symbol_rate = symbols_per_second(s);
	if (stream_rate_by_hand(s)) {
		p.valid = true;
		p.mux = obs_data_get_int(s, S_STREAM_RATE) * 1000.0;
	} else if (is_dvbs(s)) {
		const dvbs::Fec *fec = dvbs::find_fec(obs_data_get_string(s, S_FEC));
		p.valid = fec != nullptr;
		if (!p.valid)
			return p;
		p.channel = dvbs::ts_bitrate(*fec, symbol_rate);
		p.rolloff_pct = dvbs::ROLLOFF_PCT;
	} else {
		dvbs2::Config c = modulation(s);
		p.valid = c.valid();
		if (!p.valid)
			return p;
		p.channel = c.ts_bitrate(symbol_rate);
		p.rolloff_pct = c.rolloff_pct;
	}
	if (p.channel > 0)
		p.mux = p.channel * (mode == "udp" || mode == "stream" ? UDP_SHARE : 1);
	if (mode == "udp" && !is_dvbs(s))
		p.rolloff_pct = 20; /* the firmware's own filter */
	p.audio = (int)obs_data_get_int(s, S_ARATE) * 1000;
	const int fit = auto_video_bitrate(p.mux, p.audio, AudioEncoder::sample_rate_for(p.audio), (double)obs_data_get_int(s, S_FPS));
	p.video = fit;
	if (!obs_data_get_bool(s, S_VAUTO)) /* never more than fits */
		p.video = std::min(fit, (int)obs_data_get_int(s, S_VRATE) * 1000);
	return p;
}

/* A Pluto on a real network. 192.168.2.1 is its network link over USB, which is
 * no faster than USB itself. */
static bool is_network_uri(const std::string &uri)
{
	return uri.compare(0, 3, "ip:") == 0 && uri.size() > 3 && uri != "ip:192.168.2.1";
}

/* Measured on a Pluto+ with release 0.5.16.7: in these modes its modulator does
 * not keep up and leaves a gap in every frame, so receivers may not lock. Only a
 * warning, because other versions of the firmware may be better. */
std::string firmware_warning(obs_data_t *s)
{
	const std::string fec = obs_data_get_string(s, S_FEC);
	if (strcmp(obs_data_get_string(s, S_MODE), "udp") || is_dvbs(s) || obs_data_get_int(s, S_SR) <= 2000 ||
	    strcmp(obs_data_get_string(s, S_MODULATION), "QPSK") || obs_data_get_bool(s, S_FRAME))
		return "";
	if (fec == "2/3" && !obs_data_get_bool(s, S_PILOTS))
		return "Warning: receivers may not lock. Firmware 0.5.16.7 leaves gaps in the signal with QPSK 2/3 at this rate. "
		       "Pilots, short frames or another FEC avoid it.";
	if (fec == "5/6")
		return "Warning: receivers may not lock. Firmware 0.5.16.7 leaves gaps in the signal with QPSK 5/6 at this rate. "
		       "Short frames or another FEC avoid it.";
	return "";
}

FreqPlan plan_frequency(obs_data_t *s)
{
	FreqPlan f;
	const double channel = obs_data_get_double(s, S_CHANNEL); /* 0: other */
	const std::string conv = obs_data_get_string(s, S_UPCONV);
	const double lo = obs_data_get_double(s, S_LO);
	f.air = f.radio = channel > 0 ? channel : obs_data_get_double(s, S_FREQ);
	f.converted = conv == "below" || conv == "above";
	f.invert = conv == "above";
	if (f.converted) {
		if (lo <= 0) {
			f.error = "Enter the up-converter's LO frequency.";
			return f;
		}
		f.radio = f.invert ? lo - f.air : f.air - lo;
		if (f.radio <= 0) {
			f.error = f.invert ? "The up-converter LO must be above the transmit frequency."
					   : "The up-converter LO must be below the transmit frequency.";
			return f;
		}
	}
	const RadioInfo *radio = radio_info(obs_data_get_string(s, S_MODE));
	if (radio && !radio->covers(f.radio)) {
		char b[160];
		snprintf(b, sizeof(b), "The %s would need %.6f MHz, which is outside its range.", radio->name, f.radio);
		f.error = b;
	}
	return f;
}

/* ---- the output ------------------------------------------------------- */

class DatvOutput {
public:
	explicit DatvOutput(obs_output_t *o) : output(o) {}
	~DatvOutput()
	{
		stop();
		if (tx_thread.joinable())
			tx_thread.join();
		clear_queue();
	}
	bool start();
	void stop()
	{
		{
			std::lock_guard<std::mutex> m(media_lock);
			std::lock_guard<std::mutex> g(wait_lock);
			stopping = true;
		}
		wait_cv.notify_all();
		if (running)
			phase_changed();
	}
	void on_video(struct video_data *v);
	void on_audio(struct audio_data *a);
	std::string status();
	bool is_running() const { return running; }
	Phase phase() const { return !running ? Phase::Idle : stopping ? Phase::Stopping : on_air ? Phase::OnAir : Phase::Connecting; }
	/* Any thread: the level the user asks for */
	void set_gain(double db)
	{
		if (db == gain)
			return;
		gain_changed = Clock::now(); /* before gain, see level() */
		gain = db;
	}
	std::atomic<uint64_t> bytes{0};
	std::atomic<uint64_t> dropped{0};

private:
	void run();
	bool transmit(std::string &err, int &code);
	bool run_modulator(std::string &err);
	bool run_ts(std::string &err);
	void encode_loop();
	void clear_queue()
	{
		std::lock_guard<std::mutex> g(q_lock);
		for (auto *f : queue)
			av_frame_free(&f);
		queue.clear();
	}
	void set_state(const std::string &s)
	{
		std::lock_guard<std::mutex> g(state_lock);
		state = s;
	}
	bool wait_stop(Clock::time_point until)
	{
		std::unique_lock<std::mutex> g(wait_lock);
		return wait_cv.wait_until(g, until, [this] { return stopping.load(); });
	}

	obs_output_t *output;
	std::thread tx_thread;
	std::atomic<bool> stopping{false}, accepting{false}, running{false}, on_air{false};
	std::mutex wait_lock, state_lock;
	std::mutex media_lock; /* after stop() we never attach to the OBS video */
	std::condition_variable wait_cv;
	std::string state;
	Clock::time_point started{};
	std::atomic<double> gain{-90};
	std::atomic<Clock::time_point> gain_changed{Clock::time_point{}};
	double settled_gain = -90; /* transmit thread */
	double level();

	/* settings for this run */
	std::string mode, host, file, callsign, provider, warning;
	bool use_dvbs = false, rate_by_hand = false;
	dvbs2::Config mod_cfg;             /* DVB-S2 */
	const dvbs::Fec *dvbs_fec = nullptr; /* DVB-S */
	int symbol_rate = 0, port = 0;
	const RadioInfo *radio = nullptr; /* null for a UDP stream or a file */
	RadioTx::Config radio_cfg;
	std::atomic<uint64_t> gaps{0}; /* in the signal, as far as the radio can tell */
	F5oeoTx::Config f5oeo_cfg;
	std::unique_ptr<F5oeoTx> f5oeo;
	FreqPlan freq;
	RatePlan rates;
	VideoEncoder::Config vcfg;
	int channels = 1;
	int delay_ms = 1000;

	std::unique_ptr<TsMux> mux;
	std::unique_ptr<VideoEncoder> venc;
	AudioEncoder aenc;

	/* frame queue between the OBS video thread and the encoder */
	std::mutex q_lock;
	std::condition_variable q_cv;
	std::deque<AVFrame *> queue;
	int64_t first_ts = -1, last_index = -1;
	std::atomic<bool> encoder_failed{false};
};

static bool parse_size(const char *s, int &w, int &h)
{
	return s && sscanf(s, "%dx%d", &w, &h) == 2 && w >= 64 && h >= 64 && w <= 1920 && h <= 1088;
}

bool DatvOutput::start()
{
	if (running)
		return false;
	if (tx_thread.joinable())
		tx_thread.join();
	clear_queue();

	obs_data_t *s = obs_output_get_settings(output);
	std::string err;
	callsign = obs_data_get_string(s, S_CALL);
	provider = obs_data_get_string(s, S_PROVIDER);
	mode = obs_data_get_string(s, S_MODE);
	const bool stream = mode == "stream";
	host = obs_data_get_string(s, stream ? S_STREAM_HOST : S_HOST);
	if (stream) { /* pasted addresses often have spaces around them */
		host.erase(0, host.find_first_not_of(" \t"));
		host.erase(host.find_last_not_of(" \t") + 1);
	}
	file = obs_data_get_string(s, S_FILE);
	port = (int)obs_data_get_int(s, stream ? S_STREAM_PORT : S_PORT);
	symbol_rate = (int)symbols_per_second(s);
	use_dvbs = is_dvbs(s);
	mod_cfg = modulation(s);
	dvbs_fec = dvbs::find_fec(obs_data_get_string(s, S_FEC));
	rates = plan_rates(s);
	rate_by_hand = stream_rate_by_hand(s);
	settled_gain = gain = obs_data_get_double(s, S_GAIN);
	warning = firmware_warning(s);
	delay_ms = (int)obs_data_get_int(s, S_DELAY);
	channels = obs_data_get_bool(s, S_STEREO) && rates.audio >= 24000 ? 2 : 1;

	radio = radio_info(mode);
	radio_cfg = {};
	const bool hackrf = mode == "hackrf", lime = mode == "lime", muntjac = mode == "muntjac";
	radio_cfg.address = obs_data_get_string(s, hackrf ? S_HACKRF_SERIAL : lime ? S_LIME_SERIAL : muntjac ? S_MUNTJAC_PORT : S_URI);
	freq = plan_frequency(s);
	radio_cfg.freq_hz = freq.radio * 1e6;
	radio_cfg.symbol_rate = symbol_rate;
	radio_cfg.ptt = obs_data_get_bool(s, S_PTT);
	radio_cfg.amp = obs_data_get_bool(s, S_HACKRF_AMP);
	if (const dvbs2::ModCod *m = dvbs2::find_modcod(mod_cfg.modcod)) {
		radio_cfg.psk8 = m->constellation == dvbs2::Constellation::PSK8;
		radio_cfg.fec = m->rate;
	}
	radio_cfg.short_frames = mod_cfg.short_frames;
	radio_cfg.pilots = mod_cfg.pilots;
	const std::string limit = radio_limit(s);
	if (char *dir = obs_module_file(hackrf ? "hackrf" : lime ? "lime" : muntjac ? "muntjac" : "libiio")) {
		radio_cfg.library_dir = dir;
		bfree(dir);
	}

	vcfg = {};
	vcfg.h264 = !strcmp(obs_data_get_string(s, S_FORMAT), "h264");
	vcfg.codec = obs_data_get_string(s, S_CODEC);
	vcfg.fps = (int)obs_data_get_int(s, S_FPS);
	vcfg.effort = (int)obs_data_get_int(s, S_EFFORT);
	vcfg.bitrate = rates.video;
	vcfg.vbv_ms = delay_ms * 7 / 10;
	const bool size_ok = parse_size(obs_data_get_string(s, S_SIZE), vcfg.width, vcfg.height);
	obs_output_set_mixer(output, (size_t)obs_data_get_int(s, S_TRACK) - 1);
	obs_data_release(s);

	while (!callsign.empty() && callsign.back() == ' ')
		callsign.pop_back();
	if (callsign.empty())
		err = "Enter your callsign first. It is sent as the service name.";
	else if (radio && !freq.error.empty())
		err = freq.error;
	else if (mode == "udp" && freq.invert)
		err = "The F5OEO firmware cannot invert the spectrum, which an up-converter with its LO above needs.";
	else if (mode == "udp" && F5oeoTx::firmware_callsign(callsign).empty())
		err = "The callsign must begin with letters or digits for the F5OEO firmware.";
	else if (!limit.empty())
		err = limit;
	else if (!rates.valid)
		err = use_dvbs ? "This FEC is not part of DVB-S."
			       : "This combination of modulation, FEC and frame length is not part of DVB-S2.";
	else if (symbol_rate < 125000 || symbol_rate > 4000000)
		err = "The symbol rate must be between 125 and 4000 kS/s.";
	else if (mode == "pluto" && symbol_rate > 2000000 && !is_network_uri(radio_cfg.address))
		err = "Above 2000 kS/s the Pluto must be on a wired gigabit network, because USB is too slow. "
		      "Set the Pluto address to ip: and its network address (192.168.2.1 is the USB link).";
	else if (!size_ok)
		err = "The picture size must look like 1280x720.";
	else if (rates.video < 40000)
		err = rate_by_hand ? "Too little room for video. Use a higher stream bitrate, or less audio."
				   : "Too little room for video. Use a higher symbol rate or FEC, or less audio.";
	else if (stream && host.empty())
		err = "Enter the address of the device that receives the UDP stream.";
	else if ((mode == "tsfile" || mode == "iqfile") && file.empty())
		err = "Choose a file name first.";

	f5oeo_cfg = {};
	f5oeo_cfg.host = host;
	f5oeo_cfg.ts_port = port;
	f5oeo_cfg.freq_hz = freq.radio * 1e6;
	f5oeo_cfg.symbol_rate = symbol_rate;
	f5oeo_cfg.dvbs = use_dvbs;
	f5oeo_cfg.callsign = callsign;
	if (use_dvbs && dvbs_fec) {
		f5oeo_cfg.fec = dvbs_fec->name;
	} else if (const dvbs2::ModCod *m = use_dvbs ? nullptr : dvbs2::find_modcod(mod_cfg.modcod)) {
		f5oeo_cfg.fec = m->fec;
		f5oeo_cfg.modulation = m->modulation;
		f5oeo_cfg.short_frames = mod_cfg.short_frames;
		f5oeo_cfg.pilots = mod_cfg.pilots;
	}

	struct obs_video_info ovi;
	if (err.empty() && obs_get_video_info(&ovi)) {
		const double obs_fps = (double)ovi.fps_num / ovi.fps_den;
		if (vcfg.fps > obs_fps + 0.01)
			err = "OBS runs at fewer frames per second than the requested transmit rate.";
	}
	if (!err.empty()) {
		obs_output_set_last_error(output, err.c_str());
		set_state("Not transmitting: " + err);
		plog(LOG_WARNING, "%s", err.c_str());
		return false;
	}
	if (!obs_output_can_begin_data_capture(output, OBS_OUTPUT_AV))
		return false;

	stopping = false;
	running = true;
	on_air = false;
	accepting = false;
	encoder_failed = false;
	bytes = 0;
	dropped = 0;
	gaps = 0;
	first_ts = last_index = -1;
	set_state("Connecting...");
	tx_thread = std::thread([this] { run(); });
	phase_changed();
	return true;
}

/* Called on the OBS video thread: pick the frames for our own frame rate */
void DatvOutput::on_video(struct video_data *v)
{
	if (!accepting)
		return;
	const int64_t ts = (int64_t)v->timestamp;
	if (first_ts < 0)
		first_ts = ts;
	/* The 1 ms keeps rounding from skipping a frame */
	const int64_t index = (ts - first_ts + 1000000) * vcfg.fps / 1000000000;
	if (index <= last_index)
		return;
	last_index = index;

	{
		std::lock_guard<std::mutex> g(q_lock);
		if (queue.size() >= 8) { /* encoder too slow */
			dropped++;
			return;
		}
	}
	AVFrame *f = av_frame_alloc();
	f->format = venc->pix_fmt();
	f->width = vcfg.width;
	f->height = vcfg.height;
	if (av_frame_get_buffer(f, 0) < 0) {
		av_frame_free(&f);
		return;
	}
	const bool nv12 = f->format == AV_PIX_FMT_NV12;
	for (int p = 0; p < (nv12 ? 2 : 3); p++) {
		const int h = p ? vcfg.height / 2 : vcfg.height;
		const int w = p && !nv12 ? vcfg.width / 2 : vcfg.width;
		for (int y = 0; y < h; y++)
			memcpy(f->data[p] + (ptrdiff_t)y * f->linesize[p], v->data[p] + (size_t)y * v->linesize[p], w);
	}
	f->pts = index;
	f->color_range = AVCOL_RANGE_MPEG;
	f->colorspace = AVCOL_SPC_BT709;
	f->color_primaries = AVCOL_PRI_BT709;
	f->color_trc = AVCOL_TRC_BT709;
	f->sample_aspect_ratio = {1, 1};
	{
		std::lock_guard<std::mutex> g(q_lock);
		queue.push_back(f);
	}
	q_cv.notify_one();
}

void DatvOutput::on_audio(struct audio_data *a)
{
	if (!accepting)
		return;
	const float *planes[2] = {(const float *)a->data[0], (const float *)a->data[1]};
	aenc.encode(planes, a->frames, (int64_t)a->timestamp,
		    [this](const uint8_t *d, size_t n, int64_t pts) { mux->push_audio(d, n, pts); });
}

void DatvOutput::encode_loop()
{
	auto sink = [this](const uint8_t *d, size_t n, int64_t pts, int64_t dts, bool key) {
		auto ns = [this](int64_t i) { return first_ts + i * 1000000000 / vcfg.fps; };
		mux->push_video(d, n, ns(pts), ns(dts), key);
	};
	for (;;) {
		AVFrame *f;
		{
			std::unique_lock<std::mutex> g(q_lock);
			q_cv.wait(g, [this] { return !queue.empty() || !accepting; });
			if (!accepting)
				return;
			f = queue.front();
			queue.pop_front();
		}
		const bool ok = venc->encode(f, sink);
		av_frame_free(&f);
		if (!ok) {
			encoder_failed = true;
			return;
		}
	}
}

/* The level to transmit now. Typing "-25" passes through -2 dB, so more power has
 * to wait until the value has not changed for a second. Less power never waits. */
double DatvOutput::level()
{
	const double want = gain;
	if (want <= settled_gain || Clock::now() - gain_changed.load() >= std::chrono::seconds(1))
		settled_gain = want;
	return settled_gain;
}

/* Not os_fopen: on Windows that FILE belongs to the C runtime of OBS, and
 * writing to it with ours locks up. */
static FILE *create_file(const std::string &name)
{
#ifdef _WIN32
	int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, nullptr, 0);
	std::vector<wchar_t> w(n);
	MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);
	return _wfopen(w.data(), L"wb");
#else
	return fopen(name.c_str(), "wb");
#endif
}

/* ---- modulator path: radio or IQ file --------------------------------- */

bool DatvOutput::run_modulator(std::string &err)
{
	/* A file has the samples the Pluto would get */
	std::unique_ptr<RadioTx> tx = create_radio(radio ? mode : "pluto");
	const int osr = tx->samples_per_symbol(symbol_rate);
	const long long fs = (long long)symbol_rate * osr;
	/* 25 ms blocks */
	const bool symbols_only = osr == 1; /* DVB-S2 frames, see samples_per_symbol() */
	const size_t block = symbols_only ? (size_t)mod_cfg.plframe_symbols() : std::max<size_t>(4096, (size_t)(fs / 40 / 1024) * 1024);

	FILE *f = nullptr;
	if (radio) {
		radio_cfg.sample_rate = fs;
		radio_cfg.buffer_samples = block;
		const bool opened = tx->open(radio_cfg, err);
		if (!tx->library().empty())
			plog(LOG_INFO, "Using %s", tx->library().c_str());
		if (!opened)
			return false;
		plog(LOG_INFO, "%s: %.6f MHz, %lld S/s (%d per symbol)", tx->device().c_str(), radio_cfg.freq_hz / 1e6, fs, osr);
		if (freq.converted)
			plog(LOG_INFO, "On air at %.6f MHz through the up-converter%s", freq.air,
			     freq.invert ? ", spectrum inverted to match" : "");
	} else {
		f = create_file(file);
		if (!f) {
			err = "Cannot write " + file;
			return false;
		}
		plog(LOG_INFO, "Writing int16 IQ at %lld S/s to %s", fs, file.c_str());
	}

	std::unique_ptr<dvbs2::SymbolSource> mod;
	if (use_dvbs)
		mod.reset(new dvbs::Modulator(*dvbs_fec));
	else
		mod.reset(new dvbs2::Modulator(mod_cfg));
	dvbs2::Interpolator shaper(osr, rates.rolloff_pct / 100.f);
	std::vector<int16_t> iq;
	std::vector<dvbs2::cf> mirrored;
	size_t used = 0; /* int16 values already taken from iq */
	/* Sending takes much of the time at 8 MS/s, and at 4 MS/s to a Pluto on USB, so the
	 * next block is made meanwhile. One thread is enough, and proven, at the lower rates. */
	const bool parallel = symbol_rate > 2000000 || (radio && mode == "pluto" && fs >= 4000000);
	bool keyed = false, ok = true;
	double current_gain = 0;
	uint64_t blocks = 0;
	const auto t0 = Clock::now();
	started = t0;
	set_state(radio ? "ON AIR" : "Writing IQ file");
	if (f) {
		on_air = true;
		phase_changed();
	}

	std::vector<int16_t> current, next;
	auto make_block = [&] {
#ifdef _WIN32
		if (parallel)
			SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#endif
		while ((iq.size() - used) / 2 < block) {
			if (used) {
				iq.erase(iq.begin(), iq.begin() + (ptrdiff_t)used);
				used = 0;
			}
			auto &sym = mod->next_frame([this](uint8_t *p) {
				mux->next_packet(p, (int64_t)os_gettime_ns());
				bytes += 188;
			});
			const dvbs2::cf *symbols = sym.data();
			if (radio && freq.invert) { /* the converter mirrors it back */
				mirrored.resize(sym.size());
				for (size_t i = 0; i < sym.size(); i++)
					mirrored[i] = std::conj(sym[i]);
				symbols = mirrored.data();
			}
			if (symbols_only)
				for (size_t i = 0; i < sym.size(); i++)
					for (float v : {symbols[i].real(), symbols[i].imag()})
						iq.push_back((int16_t)std::lrintf(v * 16384));
			else
				shaper.process(symbols, sym.size(), IQ_RMS, iq);
		}
		next.assign(iq.begin() + (ptrdiff_t)used, iq.begin() + (ptrdiff_t)(used + block * 2));
		used += block * 2;
	};
	/* Declared last: it waits for its thread before the rest goes away */
	std::future<void> pending;

	while (!stopping && ok) {
		if (encoder_failed) {
			err = "The video encoder failed.";
			ok = false;
			break;
		}
		if (parallel) {
			if (!pending.valid()) /* first block */
				pending = std::async(std::launch::async, make_block);
			pending.get();
			current.swap(next);
			pending = std::async(std::launch::async, make_block);
		} else {
			make_block();
			current.swap(next);
		}
		if (f) {
			ok = fwrite(current.data(), 4, block, f) == block;
			if (!ok)
				err = "Disk full?";
			wait_stop(t0 + std::chrono::microseconds((int64_t)(1e6 * (double)(blocks * block) / (double)fs)));
		} else {
			ok = tx->write(current.data(), block, err);
			/* Only key up once valid signal has reached the DAC */
			const double want = level();
			if (ok && !keyed && tx->signal_present()) {
				ok = tx->key(want, err);
				keyed = true;
				on_air = true;
				phase_changed();
				current_gain = want;
			} else if (keyed && want != current_gain) {
				tx->set_gain(want);
				current_gain = want;
			}
			gaps = tx->gaps();
		}
		blocks++;
	}
	tx->close(); /* RF off before anything else */
	if (pending.valid())
		pending.wait();
	if (f)
		fclose(f);
	if (gaps)
		plog(LOG_WARNING, "The signal was interrupted %llu times", (unsigned long long)gaps.load());
	if (shaper.clipped())
		plog(LOG_WARNING, "%llu samples clipped", (unsigned long long)shaper.clipped());
	return ok;
}

/* ---- transport stream path: F5OEO firmware, UDP stream or TS file ---------------- */

#ifdef _WIN32
typedef SOCKET socket_t;
#define close_socket closesocket
#else
typedef int socket_t;
#define INVALID_SOCKET (-1)
#define close_socket ::close
#endif

bool DatvOutput::run_ts(std::string &err)
{
	socket_t sock = INVALID_SOCKET;
	struct addrinfo *ai = nullptr;
	FILE *f = nullptr;
	const bool pluto = mode == "udp"; /* the F5OEO firmware, which we control */
	const bool udp = pluto || mode == "stream";
	if (udp) {
		const std::string address = pluto ? f5oeo->address() : host;
#ifdef _WIN32
		WSADATA wsa;
		WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
		struct addrinfo hints = {};
		hints.ai_socktype = SOCK_DGRAM;
		hints.ai_family = AF_INET;
		if (getaddrinfo(address.c_str(), std::to_string(port).c_str(), &hints, &ai) || !ai) {
			err = "Cannot resolve " + host;
			return false;
		}
		sock = socket(ai->ai_family, SOCK_DGRAM, 0);
		if (sock == INVALID_SOCKET) {
			freeaddrinfo(ai);
			err = "Cannot open a UDP socket";
			return false;
		}
		plog(LOG_INFO, "Sending %.1f kbit/s TS to udp://%s:%d", rates.mux / 1e3, address.c_str(), port);
	} else {
		f = create_file(file);
		if (!f) {
			err = "Cannot write " + file;
			return false;
		}
	}
	const auto t0 = Clock::now();
	started = t0;
	if (!pluto) {
		set_state(udp ? "SENDING UDP to " + host + ":" + std::to_string(port) : "Writing TS file");
		on_air = true;
		phase_changed();
	}
	/* The transmitter goes on once the stream has been running for a while.
	 * That waits for answers, so it has its own thread. */
	std::string key_err;
	std::future<bool> keying;
	double current_gain = 0;
	auto next_check = t0 + std::chrono::milliseconds(800);
	uint8_t buf[7 * 188];
	const double us = sizeof(buf) * 8 * 1e6 / rates.mux;
	bool ok = true;
	/* sendto fails now and then when a USB network link settles */
	int failures = 0;
	for (uint64_t n = 0; ok; n++) {
		if (wait_stop(t0 + std::chrono::microseconds((int64_t)(us * (double)n))))
			break;
		if (encoder_failed) {
			err = "The video encoder failed.";
			ok = false;
			break;
		}
		if (pluto && Clock::now() >= next_check) {
			next_check = Clock::now() + std::chrono::milliseconds(100);
			if (on_air) {
				if (!f5oeo->healthy(err)) {
					ok = false;
					break;
				}
				const double want = level();
				if (want != current_gain) {
					f5oeo->set_gain(want);
					current_gain = want;
				}
			} else if (!keying.valid()) {
				current_gain = level();
				keying = std::async(std::launch::async,
						    [&, want = current_gain] { return f5oeo->key(want, key_err); });
			} else if (keying.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
				if (!keying.get()) {
					err = key_err;
					ok = false;
					break;
				}
				on_air = true;
				set_state(warning.empty() ? "ON AIR" : "ON AIR\n" + warning);
				phase_changed();
			}
		}
		for (int i = 0; i < 7; i++)
			mux->next_packet(buf + i * 188, (int64_t)os_gettime_ns());
		bytes += sizeof(buf);
		if (udp) {
			const int r = (int)sendto(sock, (const char *)buf, sizeof(buf), 0, ai->ai_addr,
						  (int)ai->ai_addrlen);
			failures = r < 0 ? failures + 1 : 0;
			if (failures > 100) {
				err = "Cannot reach " + host;
				ok = false;
			}
		} else if (fwrite(buf, sizeof(buf), 1, f) != 1) {
			err = "Disk full?";
			ok = false;
		}
	}
	if (pluto) {
		f5oeo->abandon();
		if (keying.valid())
			keying.wait();
		std::string off_err;
		if (!f5oeo->close(off_err)) { /* RF off before anything else */
			err = off_err;
			ok = false;
		}
	}
	if (udp) {
		close_socket(sock);
		freeaddrinfo(ai);
	} else {
		fclose(f);
	}
	return ok;
}

/* ---- transmit thread -------------------------------------------------- */

bool DatvOutput::transmit(std::string &err, int &code)
{
	code = OBS_OUTPUT_ERROR;
	venc.reset(new VideoEncoder);
	if (!venc->open(vcfg, err) || !aenc.open(channels, rates.audio, err))
		return false;

	TsMux::Config mc;
	mc.service_name = callsign;
	mc.provider = provider;
	mc.h264 = vcfg.h264;
	mc.ts_bitrate = rates.mux;
	mc.audio_bitrate = rates.audio;
	mc.audio_rate = AudioEncoder::sample_rate_for(rates.audio);
	mc.delay_ms = delay_ms;
	mux.reset(new TsMux(mc));

	const dvbs2::ModCod *m = use_dvbs ? nullptr : dvbs2::find_modcod(mod_cfg.modcod);
	char channel[80] = "Rate set by hand"; /* the FEC may not even be valid then */
	if (!rate_by_hand)
		snprintf(channel, sizeof(channel), "%s %s %s, %d kS/s", m ? "DVB-S2" : "DVB-S", m ? m->modulation : "QPSK",
			 m ? m->fec : dvbs_fec->name, symbol_rate / 1000);
	plog(LOG_INFO, "%s, TS %.1f kbit/s, video %d kbit/s %dx%d@%d (%s), audio %d kbit/s",
	     channel, rates.mux / 1e3, rates.video / 1000,
	     vcfg.width, vcfg.height, vcfg.fps, venc->codec_name(), rates.audio / 1000);

	struct video_scale_info vi = {};
	vi.format = venc->pix_fmt() == AV_PIX_FMT_NV12 ? VIDEO_FORMAT_NV12 : VIDEO_FORMAT_I420;
	vi.width = (uint32_t)vcfg.width;
	vi.height = (uint32_t)vcfg.height;
	vi.range = VIDEO_RANGE_PARTIAL;
	vi.colorspace = VIDEO_CS_709;
	obs_output_set_video_conversion(output, &vi);
	struct audio_convert_info ai = {};
	ai.samples_per_sec = (uint32_t)AudioEncoder::sample_rate_for(rates.audio);
	ai.format = AUDIO_FORMAT_FLOAT_PLANAR;
	ai.speakers = channels == 2 ? SPEAKERS_STEREO : SPEAKERS_MONO;
	obs_output_set_audio_conversion(output, &ai);

	if (mode == "udp") {
		f5oeo.reset(new F5oeoTx(stopping));
		const bool ready = f5oeo->open(f5oeo_cfg, err);
		if (!f5oeo->version().empty())
			plog(LOG_INFO, "Pluto at %s, firmware %s", f5oeo->address().c_str(), f5oeo->version().c_str());
		if (!ready || stopping) {
			std::string off_err;
			if (!f5oeo->close(off_err)) {
				err = off_err;
				return false;
			}
			return stopping;
		}
		if (!warning.empty())
			plog(LOG_WARNING, "%s", warning.c_str());
		plog(LOG_INFO, "Pluto set to %.6f MHz%s", freq.radio, freq.converted ? ", behind an up-converter" : "");
	}
	if (stopping)
		return true;
	accepting = true;
	std::thread enc([this] { encode_loop(); });
	bool ok = true, attached = false;
	{
		std::lock_guard<std::mutex> g(media_lock);
		if (!stopping) {
			/* OBS replaces these when a profile or its video settings
			 * change, and only tells its own outputs. The ones from
			 * our creation may be gone by now. */
			obs_output_set_media(output, obs_get_video(), obs_get_audio());
			attached = ok = obs_output_begin_data_capture(output, OBS_OUTPUT_AV);
		}
	}
	if (!ok) {
		err = "OBS refused to start the output.";
	} else if (attached) {
		ok = ((radio && radio->iq) || mode == "iqfile") ? run_modulator(err) : run_ts(err);
	}
	std::string off_err;
	if (f5oeo && !f5oeo->close(off_err)) { /* if the stream never started */
		err = off_err;
		ok = false;
	}
	{
		std::lock_guard<std::mutex> g(q_lock);
		accepting = false;
	}
	q_cv.notify_all();
	enc.join();
	return ok;
}

void DatvOutput::run()
{
#ifdef _WIN32
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#endif
	std::string err;
	int code = OBS_OUTPUT_SUCCESS;
	const bool ok = transmit(err, code);
	f5oeo.reset(); /* switches off if a path above did not */
	if (mux) {
		auto st = mux->stats();
		plog(LOG_INFO, "Finished: %llu packets, %.1f%% null, %llu late and %llu dropped pictures, "
			       "%llu frames skipped by the encoder",
		     (unsigned long long)st.packets, st.packets ? 100.0 * st.null_packets / st.packets : 0.0,
		     (unsigned long long)st.video_late, (unsigned long long)st.video_dropped,
		     (unsigned long long)dropped.load());
	}
	running = false;
	if (ok) {
		set_state("Not transmitting");
		obs_output_end_data_capture(output);
	} else {
		plog(LOG_ERROR, "%s", err.c_str());
		set_state("Stopped: " + err);
		obs_output_set_last_error(output, err.c_str());
		obs_output_signal_stop(output, code);
	}
	phase_changed(!ok);
}

std::string DatvOutput::status()
{
	std::string s;
	{
		std::lock_guard<std::mutex> g(state_lock);
		s = state.empty() ? "Not transmitting" : state;
	}
	if (accepting && on_air && mux) { /* on_air: "started" is set */
		auto st = mux->stats();
		char b[256];
		const int sec = (int)std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - started).count();
		snprintf(b, sizeof(b),
			 "\n%02d:%02d on, encoder %s, unused capacity %.0f%%\nLate pictures %llu, dropped %llu, "
			 "encoder skips %llu",
			 std::max(0, sec / 60), std::max(0, sec % 60), venc->codec_name(),
			 st.packets ? 100.0 * st.null_packets / st.packets : 0.0, (unsigned long long)st.video_late,
			 (unsigned long long)st.video_dropped, (unsigned long long)dropped.load());
		s += b;
		if (gaps)
			s += "\nWarning: the signal was interrupted " + std::to_string(gaps.load()) +
			     " times. The computer or USB is too slow.";
	}
	return s;
}

/* ---- registration ----------------------------------------------------- */

void register_datv_output()
{
	struct obs_output_info i = {};
	i.id = DATV_OUTPUT_ID;
	i.flags = OBS_OUTPUT_AV;
	i.get_name = [](void *) { return "DATV Tx"; };
	i.create = [](obs_data_t *, obs_output_t *o) -> void * { return new DatvOutput(o); };
	i.destroy = [](void *d) { delete (DatvOutput *)d; };
	i.start = [](void *d) { return ((DatvOutput *)d)->start(); };
	i.stop = [](void *d, uint64_t) { ((DatvOutput *)d)->stop(); };
	i.raw_video = [](void *d, struct video_data *v) { ((DatvOutput *)d)->on_video(v); };
	i.raw_audio = [](void *d, struct audio_data *a) { ((DatvOutput *)d)->on_audio(a); };
	i.get_defaults = output_defaults;
	i.get_total_bytes = [](void *d) { return ((DatvOutput *)d)->bytes.load(); };
	i.get_dropped_frames = [](void *d) { return (int)((DatvOutput *)d)->dropped.load(); };
	obs_register_output(&i);
}

void output_set_gain(obs_output_t *output, double db)
{
	if (auto *d = (DatvOutput *)obs_obj_get_data(output))
		d->set_gain(db);
}

bool output_running(obs_output_t *output)
{
	auto *d = (DatvOutput *)obs_obj_get_data(output);
	return d && d->is_running();
}

Phase output_phase(obs_output_t *output)
{
	auto *d = (DatvOutput *)obs_obj_get_data(output);
	return d ? d->phase() : Phase::Idle;
}

void output_stop(obs_output_t *output)
{
	/* obs_output_stop ignores outputs that are still connecting, and
	 * obs_output_force_stop on an idle output makes its destruction hang. */
	if (obs_output_active(output))
		obs_output_stop(output);
	else if (auto *d = (DatvOutput *)obs_obj_get_data(output))
		d->stop();
}

std::string output_status(obs_output_t *output)
{
	auto *d = (DatvOutput *)obs_obj_get_data(output);
	return d ? d->status() : "";
}
