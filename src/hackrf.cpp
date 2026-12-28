/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hackrf.h"
#include "dynlib.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

/* The level is the gain of the transmit VGA, 0 to 47 dB in steps of 1 dB */
static const int MAX_VGA = 47;

/* ---- libhackrf, loaded dynamically ------------------------------------ */

/* These have the layout of hackrf_transfer, hackrf_m0_state and
 * read_partid_serialno_t in hackrf.h */
struct HackrfTx::Transfer {
	void *device;
	uint8_t *buffer;
	int buffer_length;
	int valid_length;
	void *rx_ctx, *tx_ctx;
};

struct M0State {
	uint16_t requested_mode, request_flag;
	uint32_t active_mode, m0_count, m4_count;
	uint32_t num_shortfalls, longest_shortfall, shortfall_limit;
	uint32_t threshold, next_mode, error;
};

struct PartSerial {
	uint32_t part[2], serial[4];
};

static const int NOT_FOUND = -5, IS_STREAMING = 1;

struct HackrfLib {
	int (*init)();
	int (*exit)();
	const char *(*error_name)(int);
	int (*open_by_serial)(const char *, void **);
	int (*close)(void *);
	int (*version_string_read)(void *, char *, uint8_t);
	int (*set_freq)(void *, uint64_t);
	int (*set_sample_rate)(void *, double);
	int (*set_filter)(void *, uint32_t);
	int (*set_amp)(void *, uint8_t);
	int (*set_vga)(void *, uint32_t);
	int (*set_antenna)(void *, uint8_t);
	int (*start_tx)(void *, int (*)(void *), void *);
	int (*stop_tx)(void *);
	int (*is_streaming)(void *);
	int (*serial_read)(void *, PartSerial *);
	/* Not in older versions */
	int (*reset)(void *);
	int (*get_m0_state)(void *, M0State *);
	const char *(*library_release)();
};
/* It is still on the USB bus, but its commands fail or its samples do not move. Both
 * were seen, rarely, on a HackRF One with firmware 2024.02.1. */
static const char *NO_ANSWER = "The HackRF does not respond. Unplug it and plug it in again.";

static HackrfLib lib;
static std::string lib_description;

static bool bind(void *h)
{
	Symbols s{h};
	s.get(lib.init, "hackrf_init");
	s.get(lib.exit, "hackrf_exit");
	s.get(lib.error_name, "hackrf_error_name");
	s.get(lib.open_by_serial, "hackrf_open_by_serial");
	s.get(lib.close, "hackrf_close");
	s.get(lib.version_string_read, "hackrf_version_string_read");
	s.get(lib.set_freq, "hackrf_set_freq");
	s.get(lib.set_sample_rate, "hackrf_set_sample_rate");
	s.get(lib.set_filter, "hackrf_set_baseband_filter_bandwidth");
	s.get(lib.set_amp, "hackrf_set_amp_enable");
	s.get(lib.set_vga, "hackrf_set_txvga_gain");
	s.get(lib.set_antenna, "hackrf_set_antenna_enable");
	s.get(lib.start_tx, "hackrf_start_tx");
	s.get(lib.stop_tx, "hackrf_stop_tx");
	s.get(lib.is_streaming, "hackrf_is_streaming");
	s.get(lib.serial_read, "hackrf_board_partid_serialno_read");
	if (!s.ok)
		return false;
	s.get(lib.reset, "hackrf_reset");
	s.get(lib.get_m0_state, "hackrf_get_m0_state");
	s.get(lib.library_release, "hackrf_library_release");
	lib_description = std::string("libhackrf ") + (lib.library_release ? lib.library_release() : "(old)") + ", " +
			  lib_path(h, "hackrf_init");
	return true;
}

static bool load_hackrf(const std::string &dir, std::string &err)
{
	static std::mutex m;
	static bool loaded = false;
	std::lock_guard<std::mutex> g(m);
	if (loaded)
		return true;
	std::vector<std::string> names;
#ifdef _WIN32
	if (!dir.empty())
		names.push_back(dir + "\\hackrf.dll");
	names.push_back("hackrf.dll");
#else
	(void)dir;
	names = {"libhackrf.so.0", "libhackrf.0.dylib", "/opt/homebrew/lib/libhackrf.dylib", "/usr/local/lib/libhackrf.dylib"};
#endif
	for (auto &n : names) {
		void *h = open_lib(n);
		if (!h)
			continue;
		if ((loaded = bind(h)))
			return true;
		close_lib(h);
	}
	err = "libhackrf was not found, or it is too old. Install it (see README).";
	return false;
}

std::string HackrfTx::library() const
{
	return lib_description;
}

/* ---- radio ------------------------------------------------------------ */

/* At least 8 MS/s: the narrowest analogue filter is 1.75 MHz wide, so at lower rates
 * it would let the images of the signal through. It also spreads the noise of the
 * 8 bit converter. */
int HackrfTx::samples_per_symbol(int symbol_rate) const
{
	int osr = 3;
	while ((double)symbol_rate * osr < 8e6)
		osr++;
	return osr;
}

/* The filters of the MAX2837 */
static uint32_t filter_for(int symbol_rate)
{
	static const uint32_t widths[] = {1750000, 2500000, 3500000, 5000000,  5500000,  6000000,  7000000,  8000000,
					  9000000, 10000000, 12000000, 14000000, 15000000, 20000000, 24000000, 28000000};
	for (uint32_t w : widths)
		if (w >= symbol_rate * 1.5)
			return w;
	return 28000000;
}

/* As quiet as it can be while it is in transmit mode */
bool HackrfTx::silence()
{
	const bool vga = lib.set_vga(dev_, 0) == 0;
	const bool amp = lib.set_amp(dev_, 0) == 0;
	return vga && amp;
}

bool HackrfTx::open(const Config &cfg, std::string &err)
{
	close();
	cfg_ = cfg;
	if (!load_hackrf(cfg.library_dir, err))
		return false;
	const int r = lib.init();
	if (r) {
		err = std::string("libhackrf does not start: ") + lib.error_name(r);
		return false;
	}
	initialised_ = true;
	serial_ = cfg.address;
	/* Its USB input can jam, seen on a HackRF One with firmware 2024.02.1. It then
	 * takes no samples from any program until it is reset or unplugged. Nothing is
	 * radiated meanwhile. */
	for (int attempt = 0;; attempt++) {
		if (!connect(attempt ? 5000 : 0, err) || !start(err)) {
			close();
			return false;
		}
		if (samples_flow())
			return true;
		if (attempt) {
			err = NO_ANSWER;
			close();
			return false;
		}
		resets_++;
		disconnect(true);
	}
}

/* Opens the device, waiting for it to come back after a reset */
bool HackrfTx::connect(int wait_ms, std::string &err)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
	const char *serial = serial_.empty() ? nullptr : serial_.c_str();
	int r;
	while ((r = lib.open_by_serial(serial, &dev_)) != 0 && std::chrono::steady_clock::now() < until)
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
	if (!r) {
		/* From now on always this one, if there are several */
		PartSerial id = {};
		if (lib.serial_read(dev_, &id) == 0) {
			char b[40];
			snprintf(b, sizeof(b), "%08x%08x%08x%08x", id.serial[0], id.serial[1], id.serial[2], id.serial[3]);
			serial_ = b;
		}
		/* It still transmits if a program crashed on the air. Closing is
		 * the only way to end that: stop_tx does nothing unless this
		 * program has started it. */
		silence();
		lib.close(dev_);
		r = lib.open_by_serial(serial_.empty() ? nullptr : serial_.c_str(), &dev_);
	}
	if (!r)
		return true;
	dev_ = nullptr;
	if (r != NOT_FOUND)
		err = std::string("Cannot open the HackRF. Is another program using it? (") + lib.error_name(r) + ")";
	else if (cfg_.address.empty())
		err = "No HackRF found. Check the cable. After a crash, unplug it and plug it in again.";
	else
		err = "No HackRF with serial number " + cfg_.address + " found.";
	return false;
}

/* Sets everything and starts with silence, until write() has filled the ring */
bool HackrfTx::start(std::string &err)
{
	char fw[128] = {};
	lib.version_string_read(dev_, fw, sizeof(fw) - 1);
	device_ = std::string("HackRF, firmware ") + fw;

	/* The transmit path is off now, so all the tuning is done before anything
	 * can be radiated. */
	auto step = [&](int result, const std::string &what) {
		if (result)
			err = "The HackRF rejected " + what + " (" + lib.error_name(result) + ").";
		return !result;
	};
	if (lib.set_vga(dev_, 0)) { /* any command would fail, see NO_ANSWER */
		err = NO_ANSWER;
		return false;
	}
	const bool ok = step(lib.set_amp(dev_, 0), "switching its amplifier off") &&
			step(lib.set_antenna(dev_, 0), "switching the antenna port power off") &&
			step(lib.set_sample_rate(dev_, (double)cfg_.sample_rate), "the sample rate") &&
			/* after the rate, which selects a filter of its own */
			step(lib.set_filter(dev_, filter_for(cfg_.symbol_rate)), "the filter bandwidth") &&
			step(lib.set_freq(dev_, (uint64_t)(cfg_.freq_hz + 0.5)),
			     "the frequency " + std::to_string(cfg_.freq_hz / 1e6) + " MHz");
	if (!ok)
		return false;
	ring_.assign(cfg_.buffer_samples * 2 * 6, 0);
	read_ = filled_ = 0;
	primed_ = false;
	sent_ = host_gaps_ = 0;
	transfers_ = 0;
	started_ = true; /* also after an error: it may be half on */
	return step(lib.start_tx(dev_, [](void *t) { return on_transfer((Transfer *)t); }, this), "to transmit");
}

/* libhackrf asks for 4 transfers at once, and for the next when one has gone out */
bool HackrfTx::samples_flow()
{
	std::unique_lock<std::mutex> g(lock_);
	return room_.wait_for(g, std::chrono::milliseconds(700), [this] { return transfers_ >= 8; });
}

/* On the USB thread of libhackrf */
int HackrfTx::on_transfer(Transfer *t)
{
	auto *me = (HackrfTx *)t->tx_ctx;
	const size_t want = (size_t)t->buffer_length;
	size_t n = 0;
	{
		std::lock_guard<std::mutex> g(me->lock_);
		me->transfers_++;
		if (me->primed_) {
			n = std::min(want, me->filled_);
			const size_t first = std::min(n, me->ring_.size() - me->read_);
			memcpy(t->buffer, me->ring_.data() + me->read_, first);
			memcpy(t->buffer + first, me->ring_.data(), n - first);
			me->read_ = (me->read_ + n) % me->ring_.size();
			me->filled_ -= n;
			if (n < want)
				me->host_gaps_++;
		}
	}
	memset(t->buffer + n, 0, want - n);
	t->valid_length = (int)want;
	me->sent_ += n;
	me->room_.notify_one();
	return 0;
}

bool HackrfTx::write(const int16_t *iq, size_t count, std::string &err)
{
	const size_t bytes = count * 2;
	if (!started_ || count != cfg_.buffer_samples) {
		err = "internal buffer error";
		return false;
	}
	{
		std::unique_lock<std::mutex> g(lock_);
		/* USB takes a transfer every few milliseconds, so a second is a fault */
		const bool room = room_.wait_for(g, std::chrono::seconds(1), [&] { return ring_.size() - filled_ >= bytes; });
		if (!room) {
			err = std::string("Lost contact while transmitting. ") + NO_ANSWER;
			return false;
		}
		size_t at = (read_ + filled_) % ring_.size();
		for (size_t i = 0; i < bytes; i++) {
			ring_[at] = (int8_t)std::max(-127, std::min(127, (iq[i] + 128) >> 8));
			if (++at == ring_.size())
				at = 0;
		}
		filled_ += bytes;
		if (ring_.size() - filled_ < bytes)
			primed_ = true;
	}
	if (lib.is_streaming(dev_) != IS_STREAMING) {
		err = std::string("Lost contact while transmitting. ") + NO_ANSWER;
		return false;
	}
	return true;
}

/* Four transfers of 256 kB may be waiting in libhackrf, and 32 kB in the HackRF */
bool HackrfTx::signal_present() const
{
	return sent_ >= 5 * 262144 + 32768;
}

bool HackrfTx::set_gain(double db)
{
	if (!dev_)
		return false;
	/* Rounded down: never more than was asked for, within its range */
	const int vga = std::max(0, std::min(MAX_VGA, (int)std::floor(MAX_VGA + db + 1e-6)));
	return lib.set_vga(dev_, (uint32_t)vga) == 0;
}

bool HackrfTx::key(double gain_db, std::string &err)
{
	if (cfg_.amp && lib.set_amp(dev_, 1)) {
		err = "Could not switch the amplifier of the HackRF on.";
		return false;
	}
	if (!set_gain(gain_db)) {
		err = "Could not set the output level of the HackRF.";
		return false;
	}
	return true;
}

/* The HackRF counts the times it had no samples to send */
uint64_t HackrfTx::gaps()
{
	const auto now = std::chrono::steady_clock::now();
	if (dev_ && started_ && lib.get_m0_state && now >= next_check_) {
		next_check_ = now + std::chrono::seconds(1);
		M0State m = {};
		if (lib.get_m0_state(dev_, &m) == 0) /* fails with firmware before 2022 */
			device_gaps_ = m.num_shortfalls;
	}
	return host_gaps_ + device_gaps_;
}

void HackrfTx::disconnect(bool reset)
{
	if (!dev_)
		return;
	silence();
	if (started_)
		lib.stop_tx(dev_);
	if (reset && lib.reset)
		lib.reset(dev_);
	lib.close(dev_); /* also ends the transmit mode */
	dev_ = nullptr;
	started_ = false;
}

void HackrfTx::close()
{
	disconnect(false);
	if (initialised_)
		lib.exit();
	initialised_ = false;
}
