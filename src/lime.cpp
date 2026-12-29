/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lime.h"
#include "dynlib.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

/* ---- LimeSuite, loaded dynamically ------------------------------------ */

typedef char DeviceName[256]; /* lms_info_str_t */

struct StreamStatus { /* lms_stream_status_t */
	bool active;
	uint32_t fifo_filled, fifo_size, underrun, overrun, dropped;
	double sample_rate, link_rate;
	uint64_t timestamp;
};

struct DeviceInfo { /* lms_dev_info_t */
	char device[32], expansion[32], firmware[16], hardware[16], protocol[16];
	uint64_t serial;
	char gateware[16], gateware_board[32];
};

static const int FORMAT_I16 = 1, LINK_I12 = 2;
static const bool TX = true;

struct LimeLib {
	int (*list)(DeviceName *);
	int (*open)(void **, const char *, void *);
	int (*close)(void *);
	int (*init)(void *);
	int (*enable)(void *, bool, size_t, bool);
	int (*set_rate)(void *, double, size_t);
	int (*set_freq)(void *, bool, size_t, double);
	int (*set_path)(void *, bool, size_t, size_t);
	int (*set_filter)(void *, bool, size_t, double);
	int (*calibrate)(void *, bool, size_t, double, unsigned);
	int (*read_reg)(void *, uint32_t, uint16_t *);
	int (*write_reg)(void *, uint32_t, uint16_t);
	int (*gpio_dir)(void *, const uint8_t *, size_t);
	int (*gpio_write)(void *, const uint8_t *, size_t);
	const DeviceInfo *(*info)(void *);
	int (*setup_stream)(void *, LimeStream *);
	int (*destroy_stream)(void *, LimeStream *);
	int (*start_stream)(LimeStream *);
	int (*stop_stream)(LimeStream *);
	int (*send)(LimeStream *, const void *, size_t, const void *, unsigned);
	int (*status)(LimeStream *, StreamStatus *);
	const char *(*version)();
	void (*log_handler)(void (*)(int, const char *));
};

struct LoadedLime {
	LimeLib functions;
	std::string description;
};
static std::vector<LoadedLime> loaded; /* on Windows one for each kind of driver */
static LimeLib lib;                    /* the one in use */
static std::string lib_description;

/* LimeSuite explains its errors only in its log */
static std::mutex log_lock;
static std::string last_message;

static void on_log(int level, const char *text)
{
	if (level > 1) /* 0 critical, 1 error */
		return;
	std::lock_guard<std::mutex> g(log_lock);
	last_message = text ? text : "";
	while (!last_message.empty() && (last_message.back() == '\n' || last_message.back() == '\r'))
		last_message.pop_back();
}

static std::string reason()
{
	std::lock_guard<std::mutex> g(log_lock);
	return last_message.empty() ? "" : " (" + last_message + ")";
}

static bool bind(void *h)
{
	Symbols s{h};
	s.get(lib.list, "LMS_GetDeviceList");
	s.get(lib.open, "LMS_Open");
	s.get(lib.close, "LMS_Close");
	s.get(lib.init, "LMS_Init");
	s.get(lib.enable, "LMS_EnableChannel");
	s.get(lib.set_rate, "LMS_SetSampleRate");
	s.get(lib.set_freq, "LMS_SetLOFrequency");
	s.get(lib.set_path, "LMS_SetAntenna");
	s.get(lib.set_filter, "LMS_SetLPFBW");
	s.get(lib.calibrate, "LMS_Calibrate");
	s.get(lib.read_reg, "LMS_ReadLMSReg");
	s.get(lib.write_reg, "LMS_WriteLMSReg");
	s.get(lib.gpio_dir, "LMS_GPIODirWrite");
	s.get(lib.gpio_write, "LMS_GPIOWrite");
	s.get(lib.info, "LMS_GetDeviceInfo");
	s.get(lib.setup_stream, "LMS_SetupStream");
	s.get(lib.destroy_stream, "LMS_DestroyStream");
	s.get(lib.start_stream, "LMS_StartStream");
	s.get(lib.stop_stream, "LMS_StopStream");
	s.get(lib.send, "LMS_SendStream");
	s.get(lib.status, "LMS_GetStreamStatus");
	s.get(lib.version, "LMS_GetLibraryVersion");
	s.get(lib.log_handler, "LMS_RegisterLogHandler");
	if (!s.ok)
		return false;
	lib.log_handler(on_log);
	loaded.push_back({lib, std::string("LimeSuite ") + lib.version() + ", " + lib_path(h, "LMS_Open")});
	return true;
}

static bool load_lime(const std::string &dir, std::string &err)
{
	static std::mutex m;
	std::lock_guard<std::mutex> g(m);
	if (!loaded.empty())
		return true;
	std::vector<std::string> names;
#ifdef _WIN32
	/* Only our own. FTDI's driver, which most have, first: then the other one, for a driver
	 * based on WinUSB, need not try to open a radio that it cannot use */
	names = {dir + "\\LimeSuite-ftdi.dll", dir + "\\LimeSuite.dll"};
	const bool all = true;
#else
	(void)dir;
	/* lms_stream_t has been the same since 20.01 */
	names = {"libLimeSuite.so.23.11-1", "libLimeSuite.so.22.09-1", "libLimeSuite.so.20.10-1", "libLimeSuite.so.20.01-1",
		 "libLimeSuite.so", "/opt/homebrew/lib/libLimeSuite.dylib", "/usr/local/lib/libLimeSuite.dylib"};
	const bool all = false;
#endif
	for (auto &n : names) {
		void *h = open_lib(n);
		if (h && !bind(h))
			close_lib(h);
		if (!loaded.empty() && !all)
			break;
	}
	if (loaded.empty())
		err = "LimeSuite was not found, or it is too old. Install it (see README).";
	return !loaded.empty();
}

std::string LimeTx::library() const
{
	return lib_description;
}

/* ---- radio ------------------------------------------------------------ */

/* The transmitter in the LMS7002M. LimeSuite's own gain functions are not used: they
 * change the pad and the baseband gain in several steps, and find the "best" baseband
 * gain with a measurement that gave 2 or 63 on the same LimeSDR Mini. */
static const uint32_t REG_PAD = 0x0101;  /* loss of the output pad: [10:6] linear part, [5:1] main part */
static const uint32_t REG_IAMP = 0x0108; /* [15:10] baseband gain */
static const uint32_t REG_CHANNEL = 0x0020; /* [1:0] which half the registers from 0x0100 belong to; 2 is the transmit PLL */
static const uint32_t REG_PLL = 0x0122;     /* [5:0] charge pump current of the PLL */
static const uint16_t PAD_LOSS = 0x07fe;
static const int MAX_LOSS = 31;

/* The filter and baseband gain. 0.35 of full scale, as we send, gave a MER of 36 dB at
 * 333 kS/s with a gain of 7, and 23 dB with 20. The wider filter needs more gain. */
struct Baseband {
	double filter_hz;
	int gain;
};
static Baseband baseband_for(int symbol_rate)
{
	return symbol_rate > 2000000 ? Baseband{10e6, 12} : Baseband{5e6, 7};
}

/* The chip interpolates further by itself, so images are far away, where its filter is */
int LimeTx::samples_per_symbol(int symbol_rate) const
{
	if (symbol_rate > 2000000)
		return 3; /* USB */
	int osr = 4;
	while ((double)symbol_rate * osr < 2.2e6)
		osr++;
	return osr;
}

bool LimeTx::set_loss(int loss)
{
	return lib.write_reg(dev_, REG_PAD, (uint16_t)(pad_ | loss << 6 | loss << 1)) == 0;
}

/* The second harmonic of what we send is where the oscillator runs, and pulls it. A PLL
 * with the highest charge pump current resists that better: at 2409 MHz the MER went
 * from 18 to 23 dB. Tuning somewhat beside the signal gave 35 dB, but then the carrier
 * and the image, -30 dB there and -13 dB at 3400 MHz, are on somebody else's frequency. */
bool LimeTx::stiffen_pll()
{
	uint16_t channel = 0, v = 0;
	if (lib.read_reg(dev_, REG_CHANNEL, &channel) || lib.write_reg(dev_, REG_CHANNEL, (uint16_t)((channel & ~3) | 2)))
		return false;
	const bool ok = lib.read_reg(dev_, REG_PLL, &v) == 0 && lib.write_reg(dev_, REG_PLL, v | 0x3f) == 0;
	return lib.write_reg(dev_, REG_CHANNEL, channel) == 0 && ok;
}

bool LimeTx::set_ptt(bool on)
{
	const uint8_t v = on ? 1 : 0;
	return lib.gpio_write(dev_, &v, 1) == 0;
}

bool LimeTx::find(std::string &err)
{
	on_log(1, "");
	err.clear();
	bool any = false;
	for (auto &l : loaded) {
		lib = l.functions;
		lib_description = l.description;
		if (find_with_library(any, err))
			return true;
		if (!err.empty()) /* found, but it does not open */
			return false;
	}
	if (any)
		err = "No LimeSDR Mini with serial number " + cfg_.address + " found.";
	else if (!reason().empty())
		err = "The LimeSDR Mini cannot be used. Another program has it, or it has the wrong driver (see README)" + reason() + ".";
	else
		err = "No LimeSDR Mini found. Check the cable and the driver (see README).";
	return false;
}

bool LimeTx::find_with_library(bool &any, std::string &err)
{
	std::vector<DeviceName> list(64); /* there is no way to give LimeSuite the size */
	memset(list.data(), 0, sizeof(DeviceName) * list.size());
	const int n = lib.list(list.data());
	std::string wanted = cfg_.address;
	for (auto &c : wanted)
		c = (char)toupper((unsigned char)c);
	for (int i = 0; i < n && i < (int)list.size(); i++) {
		/* "LimeSDR Mini, media=USB 3.0, module=FT601, addr=24607:1027, serial=1D...", with FTDI's
		 * library "LimeSDR Mini, media=USB 3, module=FT601, serial=1D..., index=0" */
		const std::string d = list[i];
		if (d.find("LimeSDR Mini") == std::string::npos && d.find("LimeSDR-Mini") == std::string::npos)
			continue;
		any = true;
		const size_t at = d.find("serial=");
		const std::string serial = at == std::string::npos ? "" : d.substr(at + 7, d.find(',', at) - at - 7);
		if (!wanted.empty() && serial != wanted)
			continue;
		if (lib.open(&dev_, list[i], nullptr) == 0)
			return true;
		dev_ = nullptr;
		err = "Cannot open the LimeSDR Mini. Is another program using it?" + reason();
		return false;
	}
	return false;
}

/* Everything up to a running stream, with the output at its lowest. What reaches the
 * antenna connector meanwhile was measured: only the calibration. PTT is still off. */
bool LimeTx::set_up(std::string &err)
{
	auto step = [&](int result, const std::string &what) {
		if (result)
			err = "The LimeSDR Mini rejected " + what + reason() + ".";
		return !result;
	};
	const Baseband bb = baseband_for(cfg_.symbol_rate);
	uint16_t v = 0;
	/* It may still transmit if a program crashed on the air */
	if (!step(lib.enable(dev_, TX, 0, false), "switching its transmitter off"))
		return false;
	if (cfg_.ptt) {
		const uint8_t gpio0 = 1;
		if (!set_ptt(false) || !step(lib.gpio_dir(dev_, &gpio0, 1), "GPIO0 as an output"))
			return false;
	}
	if (!step(lib.init(dev_), "its initial settings") || /* resets the chip, leaves the transmitter off */
	    !step(lib.enable(dev_, TX, 0, false), "switching its transmitter off") || !step(lib.read_reg(dev_, REG_PAD, &v), "reading a register"))
		return false;
	pad_ = v & (uint16_t)~PAD_LOSS;
	if (!step(!set_loss(MAX_LOSS), "the lowest output level") || !step(lib.set_rate(dev_, (double)cfg_.sample_rate, 0), "the sample rate") ||
	    !step(lib.set_freq(dev_, TX, 0, cfg_.freq_hz), "the frequency " + std::to_string(cfg_.freq_hz / 1e6) + " MHz") ||
	    /* LimeSuite would choose this by itself, but above 2 GHz it can leave the RF
	     * switch on the board as the previous program left it, 20 dB down */
	    !step(lib.set_path(dev_, TX, 0, cfg_.freq_hz < 2e9 ? 2 : 1), "the output path") ||
	    !step(lib.set_filter(dev_, TX, 0, bb.filter_hz), "the filter bandwidth") || !step(!stiffen_pll(), "the PLL setting") ||
	    !step(lib.read_reg(dev_, REG_IAMP, &v), "reading a register") ||
	    !step(lib.write_reg(dev_, REG_IAMP, (uint16_t)((v & 0x03ff) | bb.gain << 10)), "the baseband gain"))
		return false;
	/* Is it really at its lowest? Only then may the transmitter go on */
	if (!step(lib.read_reg(dev_, REG_PAD, &v), "reading a register") || !step((v & PAD_LOSS) != PAD_LOSS, "the lowest output level") ||
	    !step(lib.enable(dev_, TX, 0, true), "switching its transmitter on"))
		return false;
	/* Removes the carrier and the image. The chip listens to itself for that, and some
	 * of its test signal gets out, so it starts at the lowest level. That was enough at
	 * 437 and 1249 MHz, but others need more. The first level that works is then only
	 * just enough: once more with 12 dB more gave a MER of 23 instead of 19 dB at 2409 MHz.
	 * At 3400 MHz it did not help, and the test signal is strong there already. */
	auto calibrate = [&](int loss) { return set_loss(loss) ? lib.calibrate(dev_, TX, 0, bb.filter_hz, 0) : -1; };
	int loss = MAX_LOSS, calibrated = calibrate(loss);
	while (calibrated && loss > 4)
		calibrated = calibrate(loss -= 3);
	if (!calibrated && loss < MAX_LOSS && loss >= 16)
		calibrated = calibrate(loss - 6);
	if (!step(!set_loss(MAX_LOSS), "the lowest output level") || !step(calibrated, "its calibration"))
		return false;
	on_log(1, ""); /* the attempts that failed are not the reason for anything that follows */

	stream_ = {};
	stream_.is_tx = true;
	stream_.fifo_size = (uint32_t)(cfg_.buffer_samples * 5);
	stream_.throughput_vs_latency = 0.5f;
	stream_.data_format = FORMAT_I16;
	stream_.link_format = LINK_I12;
	if (!step(lib.setup_stream(dev_, &stream_), "the sample stream"))
		return false;
	streaming_ = true;
	/* 16 transfers, each of up to this many packets of 1360 samples, and as much
	 * again for the radio itself */
	const double packets = std::max(1.0, (cfg_.sample_rate / 1e6 + 5) * stream_.throughput_vs_latency);
	usb_queue_ = (size_t)(17 * packets * 1360);
	written_ = waiting_ = gaps_ = 0;
	return step(lib.start_stream(&stream_), "to start the stream");
}

bool LimeTx::open(const Config &cfg, std::string &err)
{
	close();
	cfg_ = cfg;
	if (!load_lime(cfg.library_dir, err) || !find(err))
		return false;
	if (const DeviceInfo *i = lib.info(dev_))
		device_ = std::string(i->device) + " hardware " + i->hardware + ", firmware " + i->firmware + ", gateware " + i->gateware;
	if (set_up(err))
		return true;
	close();
	return false;
}

bool LimeTx::write(const int16_t *iq, size_t count, std::string &err)
{
	if (!streaming_ || count != cfg_.buffer_samples) {
		err = "internal buffer error";
		return false;
	}
	/* LimeSuite does not report gaps. This is one for certain: more time has passed
	 * than there were samples for */
	const auto now = std::chrono::steady_clock::now();
	const double passed = std::chrono::duration<double>(now - last_write_).count() * (double)cfg_.sample_rate;
	if (signal_present() && passed > (double)(waiting_ + usb_queue_))
		gaps_++;
	const int sent = lib.send(&stream_, iq, count, nullptr, 1000);
	StreamStatus s = {};
	if (sent != (int)count || lib.status(&stream_, &s)) {
		err = "Lost contact with the LimeSDR Mini while transmitting. Check the USB cable." + reason();
		return false;
	}
	last_write_ = std::chrono::steady_clock::now();
	written_ += count;
	waiting_ = s.fifo_filled;
	return true;
}

/* What has left LimeSuite's queue may still be on its way over USB */
bool LimeTx::signal_present() const
{
	return written_ > waiting_ + usb_queue_;
}

/* The pad has steps of 1 dB down to -10 dB, then of 2 dB */
bool LimeTx::set_gain(double db)
{
	if (!dev_)
		return false;
	/* Rounded down: never more than was asked for, within its range */
	const double down = std::max(0.0, -db) - 1e-6;
	const int loss = (int)std::ceil(down <= 10 ? down : 10 + (down - 10) / 2);
	return set_loss(std::max(0, std::min(MAX_LOSS, loss)));
}

bool LimeTx::key(double gain_db, std::string &err)
{
	if (cfg_.ptt && !set_ptt(true)) {
		err = "Could not switch GPIO0 of the LimeSDR Mini on.";
		return false;
	}
	if (!set_gain(gain_db)) {
		err = "Could not set the output level of the LimeSDR Mini.";
		return false;
	}
	return true;
}

/* LMS_Close alone would leave it transmitting */
void LimeTx::close()
{
	if (!dev_)
		return;
	set_loss(MAX_LOSS);
	if (cfg_.ptt)
		set_ptt(false);
	lib.enable(dev_, TX, 0, false);
	if (streaming_) {
		lib.stop_stream(&stream_);
		lib.destroy_stream(dev_, &stream_);
	}
	streaming_ = false;
	lib.close(dev_);
	dev_ = nullptr;
}
