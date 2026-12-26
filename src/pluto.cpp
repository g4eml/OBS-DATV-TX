/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pluto.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

static const double MAX_ATTENUATION = -89.75;

/* ---- libiio, loaded dynamically, 0.x interface ----------------------------------- */

struct Iio {
	void *(*create_context_from_uri)(const char *);
	void (*context_destroy)(void *);
	int (*context_set_timeout)(void *, unsigned);
	void *(*context_find_device)(const void *, const char *);
	void *(*device_find_channel)(const void *, const char *, bool);
	int (*device_set_kernel_buffers_count)(const void *, unsigned);
	void *(*device_create_buffer)(const void *, size_t, bool);
	ptrdiff_t (*device_debug_attr_write)(const void *, const char *, const char *);
	void (*channel_enable)(void *);
	ptrdiff_t (*channel_attr_write)(const void *, const char *, const char *);
	int (*channel_attr_write_longlong)(const void *, const char *, long long);
	int (*channel_attr_write_double)(const void *, const char *, double);
	int (*channel_attr_write_bool)(const void *, const char *, bool);
	void (*buffer_destroy)(void *);
	void *(*buffer_start)(const void *);
	ptrdiff_t (*buffer_push)(void *);
};
static Iio iio;
static std::string iio_description;

/* ---- libiio 1.x, presented through the same interface ------------------
 *
 * libiio 1.x ships a compatibility library with the 0.x functions, but in the
 * Windows build of 1.0 those functions are not exported. So 1.x is used
 * directly. Errors in pointers are encoded as small negative values. */

struct Iio1 {
	void *(*create_context)(const void *, const char *);
	void (*context_destroy)(void *);
	int (*context_set_timeout)(void *, int);
	unsigned (*version_major)(const void *);
	unsigned (*version_minor)(const void *);
	void *(*context_find_device)(const void *, const char *);
	void *(*device_find_channel)(const void *, const char *, bool);
	unsigned (*device_get_channels_count)(const void *);
	void *(*device_get_buffer)(const void *, unsigned);
	const void *(*device_find_debug_attr)(const void *, const char *);
	const void *(*channel_find_attr)(const void *, const char *);
	const void *(*channel_get_device)(const void *);
	void (*channel_enable)(const void *, void *);
	void *(*create_channels_mask)(unsigned);
	void (*channels_mask_destroy)(void *);
	ptrdiff_t (*attr_write_string)(const void *, const char *);
	int (*attr_write_longlong)(const void *, long long);
	int (*attr_write_double)(const void *, double);
	int (*attr_write_bool)(const void *, bool);
	void *(*buffer_create_stream)(void *, size_t, size_t, void *);
	void (*stream_destroy)(void *);
	const void *(*stream_get_next_block)(void *);
	void *(*block_start)(const void *);
};
static Iio1 iio1;

/* One transmitter exists at a time, and only its thread gets here */
static struct {
	unsigned blocks = 4;
	void *mask = nullptr;
} v1_setup;

struct V1Buffer {
	void *stream, *mask;
	const void *block;
};

static int ptr_error(const void *p)
{
	return (uintptr_t)p >= (uintptr_t)-4095 ? (int)(intptr_t)p : 0;
}

static const int NO_ATTR = -2; /* -ENOENT */

static void use_v1()
{
	iio.create_context_from_uri = [](const char *uri) -> void * {
		void *c = iio1.create_context(nullptr, uri);
		return ptr_error(c) ? nullptr : c;
	};
	iio.context_destroy = [](void *c) {
		if (v1_setup.mask) /* enabled channels, but no buffer was made */
			iio1.channels_mask_destroy(v1_setup.mask);
		v1_setup.mask = nullptr;
		iio1.context_destroy(c);
	};
	iio.context_set_timeout = [](void *c, unsigned ms) { return iio1.context_set_timeout(c, (int)ms); };
	iio.context_find_device = iio1.context_find_device;
	iio.device_find_channel = iio1.device_find_channel;
	iio.device_set_kernel_buffers_count = [](const void *, unsigned n) {
		v1_setup.blocks = n;
		return 0;
	};
	iio.channel_enable = [](void *ch) {
		if (!v1_setup.mask)
			v1_setup.mask =
				iio1.create_channels_mask(iio1.device_get_channels_count(iio1.channel_get_device(ch)));
		if (v1_setup.mask)
			iio1.channel_enable(ch, v1_setup.mask);
	};
	iio.device_create_buffer = [](const void *dev, size_t samples, bool) -> void * {
		void *mask = v1_setup.mask, *buf = iio1.device_get_buffer(dev, 0);
		if (!mask || !buf || ptr_error(buf))
			return nullptr;
		void *stream = iio1.buffer_create_stream(buf, v1_setup.blocks, samples, mask);
		if (ptr_error(stream))
			return nullptr;
		/* The first block of an output stream comes back empty */
		const void *block = iio1.stream_get_next_block(stream);
		if (ptr_error(block)) {
			iio1.stream_destroy(stream);
			return nullptr;
		}
		v1_setup.mask = nullptr; /* now owned by the buffer */
		return new V1Buffer{stream, mask, block};
	};
	iio.device_debug_attr_write = [](const void *dev, const char *name, const char *v) -> ptrdiff_t {
		const void *a = iio1.device_find_debug_attr(dev, name);
		return a ? iio1.attr_write_string(a, v) : NO_ATTR;
	};
	iio.channel_attr_write = [](const void *ch, const char *name, const char *v) -> ptrdiff_t {
		const void *a = iio1.channel_find_attr(ch, name);
		return a ? iio1.attr_write_string(a, v) : NO_ATTR;
	};
	iio.channel_attr_write_longlong = [](const void *ch, const char *name, long long v) {
		const void *a = iio1.channel_find_attr(ch, name);
		return a ? iio1.attr_write_longlong(a, v) : NO_ATTR;
	};
	iio.channel_attr_write_double = [](const void *ch, const char *name, double v) {
		const void *a = iio1.channel_find_attr(ch, name);
		return a ? iio1.attr_write_double(a, v) : NO_ATTR;
	};
	iio.channel_attr_write_bool = [](const void *ch, const char *name, bool v) {
		const void *a = iio1.channel_find_attr(ch, name);
		return a ? iio1.attr_write_bool(a, v) : NO_ATTR;
	};
	iio.buffer_start = [](const void *b) { return iio1.block_start(((const V1Buffer *)b)->block); };
	iio.buffer_push = [](void *p) -> ptrdiff_t {
		/* Queues the current block, then waits for a free one */
		auto *b = (V1Buffer *)p;
		const void *next = iio1.stream_get_next_block(b->stream);
		if (int e = ptr_error(next))
			return e;
		b->block = next;
		return 0;
	};
	iio.buffer_destroy = [](void *p) {
		auto *b = (V1Buffer *)p;
		iio1.stream_destroy(b->stream);
		iio1.channels_mask_destroy(b->mask);
		delete b;
	};
}

/* ---- finding the library ---------------------------------------------- */

static void *open_lib(const std::string &name)
{
#ifdef _WIN32
	int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, nullptr, 0);
	std::vector<wchar_t> w(n);
	MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);
	bool path = false;
	for (auto &c : w) {
		if (c == L'/')
			c = L'\\';
		path |= c == L'\\';
	}
	return (void *)LoadLibraryExW(w.data(), nullptr, path ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
#else
	return dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

static void close_lib(void *h)
{
#ifdef _WIN32
	FreeLibrary((HMODULE)h);
#else
	dlclose(h);
#endif
}

static void *find_symbol(void *h, const char *name)
{
#ifdef _WIN32
	return (void *)GetProcAddress((HMODULE)h, name);
#else
	return dlsym(h, name);
#endif
}

static std::string lib_path(void *h, const char *symbol)
{
#ifdef _WIN32
	(void)symbol;
	wchar_t w[1024];
	DWORD n = GetModuleFileNameW((HMODULE)h, w, 1024);
	char b[3072];
	int m = n ? WideCharToMultiByte(CP_UTF8, 0, w, (int)n, b, sizeof(b), nullptr, nullptr) : 0;
	return std::string(b, (size_t)m);
#else
	Dl_info i;
	void *p = find_symbol(h, symbol);
	return p && dladdr(p, &i) && i.dli_fname ? i.dli_fname : "";
#endif
}

/* Looks functions up and remembers whether one was missing */
struct Symbols {
	void *lib;
	bool ok = true;
	template<class F> void get(F &fn, const char *name)
	{
		void *p = find_symbol(lib, name);
		if (!p)
			ok = false;
		memcpy(&fn, &p, sizeof(p));
	}
};

static bool bind_v0(void *h)
{
	Symbols s{h};
	s.get(iio.create_context_from_uri, "iio_create_context_from_uri");
	s.get(iio.context_destroy, "iio_context_destroy");
	s.get(iio.context_set_timeout, "iio_context_set_timeout");
	s.get(iio.context_find_device, "iio_context_find_device");
	s.get(iio.device_find_channel, "iio_device_find_channel");
	s.get(iio.device_set_kernel_buffers_count, "iio_device_set_kernel_buffers_count");
	s.get(iio.device_create_buffer, "iio_device_create_buffer");
	s.get(iio.device_debug_attr_write, "iio_device_debug_attr_write");
	s.get(iio.channel_enable, "iio_channel_enable");
	s.get(iio.channel_attr_write, "iio_channel_attr_write");
	s.get(iio.channel_attr_write_longlong, "iio_channel_attr_write_longlong");
	s.get(iio.channel_attr_write_double, "iio_channel_attr_write_double");
	s.get(iio.channel_attr_write_bool, "iio_channel_attr_write_bool");
	s.get(iio.buffer_destroy, "iio_buffer_destroy");
	s.get(iio.buffer_start, "iio_buffer_start");
	s.get(iio.buffer_push, "iio_buffer_push");
	void (*get_version)(unsigned *, unsigned *, char *) = nullptr;
	s.get(get_version, "iio_library_get_version");
	if (!s.ok)
		return false;
	unsigned major = 0, minor = 0;
	char tag[9] = {};
	get_version(&major, &minor, tag);
	iio_description = "libiio " + std::to_string(major) + "." + std::to_string(minor) +
			  (major ? " (through its 0.x compatibility layer), " : ", ") +
			  lib_path(h, "iio_buffer_push");
	return true;
}

static bool bind_v1(void *h)
{
	Symbols s{h};
	s.get(iio1.create_context, "iio_create_context");
	s.get(iio1.context_destroy, "iio_context_destroy");
	s.get(iio1.context_set_timeout, "iio_context_set_timeout");
	s.get(iio1.version_major, "iio_context_get_version_major");
	s.get(iio1.version_minor, "iio_context_get_version_minor");
	s.get(iio1.context_find_device, "iio_context_find_device");
	s.get(iio1.device_find_channel, "iio_device_find_channel");
	s.get(iio1.device_get_channels_count, "iio_device_get_channels_count");
	s.get(iio1.device_get_buffer, "iio_device_get_buffer");
	s.get(iio1.device_find_debug_attr, "iio_device_find_debug_attr");
	s.get(iio1.channel_find_attr, "iio_channel_find_attr");
	s.get(iio1.channel_get_device, "iio_channel_get_device");
	s.get(iio1.channel_enable, "iio_channel_enable");
	s.get(iio1.create_channels_mask, "iio_create_channels_mask");
	s.get(iio1.channels_mask_destroy, "iio_channels_mask_destroy");
	s.get(iio1.attr_write_string, "iio_attr_write_string");
	s.get(iio1.attr_write_longlong, "iio_attr_write_longlong");
	s.get(iio1.attr_write_double, "iio_attr_write_double");
	s.get(iio1.attr_write_bool, "iio_attr_write_bool");
	s.get(iio1.buffer_create_stream, "iio_buffer_create_stream");
	s.get(iio1.stream_destroy, "iio_stream_destroy");
	s.get(iio1.stream_get_next_block, "iio_stream_get_next_block");
	s.get(iio1.block_start, "iio_block_start");
	if (!s.ok)
		return false;
	use_v1();
	iio_description = "libiio " + std::to_string(iio1.version_major(nullptr)) + "." +
			  std::to_string(iio1.version_minor(nullptr)) + ", " +
			  lib_path(h, "iio_stream_get_next_block");
	return true;
}

static bool load_iio(const std::string &dir, std::string &err)
{
	static std::mutex m;
	static bool loaded = false;
	std::lock_guard<std::mutex> g(m);
	if (loaded)
		return true;

	std::vector<std::string> v0, v1;
#ifdef _WIN32
	if (!dir.empty()) {
		v0.push_back(dir + "\\libiio.dll");
		v1.push_back(dir + "\\libiio1.dll");
	}
	v0.push_back("libiio.dll");
	v1.push_back("libiio1.dll");
#else
	(void)dir;
	v0 = {"libiio.so.0", "libiio.0.dylib", "/Library/Frameworks/iio.framework/iio",
	      "/opt/homebrew/lib/libiio.dylib", "/usr/local/lib/libiio.dylib"};
	v1 = {"libiio.so.1", "libiio.1.dylib", "/Library/Frameworks/iio.framework/iio",
	      "/opt/homebrew/lib/libiio.dylib", "/usr/local/lib/libiio.dylib"};
#endif
	if (getenv("DATV_TX_LIBIIO1")) /* for testing: ignore 0.x */
		v0.clear();

	std::string unusable;
	auto attempt = [&](const std::vector<std::string> &names, bool (*bind)(void *), const char *symbol) {
		for (auto &n : names) {
			void *h = open_lib(n);
			if (!h)
				continue;
			if (bind(h))
				return true;
			std::string p = lib_path(h, symbol);
			unusable += (unusable.empty() ? "" : ", ") + (p.empty() ? n : p);
			close_lib(h);
		}
		return false;
	};
	loaded = attempt(v0, bind_v0, "iio_context_destroy") || attempt(v1, bind_v1, "iio_context_destroy");
	if (!loaded)
		err = unusable.empty() ? "libiio was not found. Install it (see README)."
				       : "The installed libiio cannot be used (" + unusable +
						 "). Install libiio 0.26 or 1.0.";
	return loaded;
}

std::string PlutoTx::library()
{
	return iio_description;
}

/* ---- radio ------------------------------------------------------------ */

bool PlutoTx::open(const Config &cfg, std::string &err)
{
	close();
	cfg_ = cfg;
	if (!load_iio(cfg.libiio_dir, err))
		return false;

	std::vector<std::string> uris;
	if (cfg.uri.empty() || cfg.uri == "auto")
		uris = {"usb:", "ip:192.168.2.1", "ip:pluto.local"};
	else
		uris = {cfg.uri};
	for (auto &u : uris) {
		ctx_ = iio.create_context_from_uri(u.c_str());
		if (ctx_) {
			uri_ = u;
			break;
		}
	}
	if (!ctx_) {
		err = "No Pluto found at " + (cfg.uri.empty() ? std::string("auto") : cfg.uri) +
		      ". Check the cable, the driver and the address.";
		return false;
	}
	iio.context_set_timeout(ctx_, 3000);

	phy_ = iio.context_find_device(ctx_, "ad9361-phy");
	dds_ = iio.context_find_device(ctx_, "cf-ad9361-dds-core-lpc");
	if (!phy_ || !dds_) {
		err = "The device at " + uri_ + " is not a Pluto (no AD936x transmitter).";
		close();
		return false;
	}
	void *tx = iio.device_find_channel(phy_, "voltage0", true);
	void *lo = iio.device_find_channel(phy_, "altvoltage1", true);
	void *di = iio.device_find_channel(dds_, "voltage0", true);
	void *dq = iio.device_find_channel(dds_, "voltage1", true);
	if (!tx || !lo || !di || !dq) {
		err = "The Pluto does not expose the expected transmit channels.";
		close();
		return false;
	}

	/* Silence first: retuning runs calibrations that would otherwise be
	 * radiated. */
	if (iio.channel_attr_write_double(tx, "hardwaregain", MAX_ATTENUATION) < 0) {
		err = "Could not set the Pluto output attenuator.";
		close();
		return false;
	}

	/* No FIR filter is needed at these sample rates. It can only be turned
	 * off while the rate is above 2.083 MS/s, hence the detour. */
	if (void *out = iio.device_find_channel(phy_, "out", false)) {
		iio.channel_attr_write_longlong(tx, "sampling_frequency", 3000000);
		iio.channel_attr_write_bool(out, "voltage_filter_fir_en", false);
	}
	int r = iio.channel_attr_write_longlong(tx, "sampling_frequency", cfg.sample_rate);
	if (r < 0) {
		err = "The Pluto rejected the sample rate " + std::to_string(cfg.sample_rate) + ".";
		close();
		return false;
	}
	/* Some set-ups leave the FPGA interpolator on; this selects "off" */
	iio.channel_attr_write_longlong(di, "sampling_frequency", cfg.sample_rate);
	iio.channel_attr_write(tx, "rf_port_select", "A");
	iio.channel_attr_write_longlong(tx, "rf_bandwidth", cfg.rf_bandwidth);
	r = iio.channel_attr_write_longlong(lo, "frequency", (long long)(cfg.freq_hz + 0.5));
	if (r < 0) {
		err = "The Pluto rejected the frequency " + std::to_string(cfg.freq_hz / 1e6) +
		      " MHz. An unmodified Pluto covers 325 to 3800 MHz.";
		close();
		return false;
	}
	iio.channel_attr_write_longlong(lo, "powerdown", 0);

	/* Test tones off, they come back when streaming stops */
	for (const char *n : {"altvoltage0", "altvoltage1", "altvoltage2", "altvoltage3"})
		if (void *c = iio.device_find_channel(dds_, n, true))
			iio.channel_attr_write_longlong(c, "raw", 0);

	iio.channel_enable(di);
	iio.channel_enable(dq);
	iio.device_set_kernel_buffers_count(dds_, 8);
	buf_ = iio.device_create_buffer(dds_, cfg.buffer_samples, false);
	if (!buf_) {
		err = "Could not create a transmit buffer. Is another program using the Pluto?";
		close();
		return false;
	}
	capacity_ = cfg.buffer_samples;
	return true;
}

bool PlutoTx::write(const int16_t *iq, size_t count, std::string &err)
{
	if (!buf_ || count != capacity_) {
		err = "internal buffer error";
		return false;
	}
	memcpy(iio.buffer_start(buf_), iq, count * 4);
	ptrdiff_t r = iio.buffer_push(buf_);
	if (r < 0) {
		err = "Lost contact with the Pluto (error " + std::to_string((long long)r) + ").";
		return false;
	}
	return true;
}

bool PlutoTx::set_gain(double db)
{
	if (!phy_)
		return false;
	if (db > 0)
		db = 0;
	if (db < MAX_ATTENUATION)
		db = MAX_ATTENUATION;
	void *tx = iio.device_find_channel(phy_, "voltage0", true);
	return iio.channel_attr_write_double(tx, "hardwaregain", db) >= 0;
}

bool PlutoTx::key(double gain_db, std::string &err)
{
	if (cfg_.gpo0_ptt) {
		/* AD936x: 0x26 bit 4 = manual GPO control, 0x27 bit 4 = GPO0 */
		ptt_ = true;
		if (iio.device_debug_attr_write(phy_, "direct_reg_access", "0x26 0x10") < 0 ||
		    iio.device_debug_attr_write(phy_, "direct_reg_access", "0x27 0x10") < 0) {
			err = "Could not switch the GPO0 PTT output.";
			return false;
		}
	}
	if (!set_gain(gain_db)) {
		err = "Could not set the Pluto output gain.";
		return false;
	}
	return true;
}

void PlutoTx::close()
{
	if (!ctx_)
		return;
	if (phy_) {
		set_gain(MAX_ATTENUATION);
		if (ptt_)
			iio.device_debug_attr_write(phy_, "direct_reg_access", "0x27 0x00");
		if (void *lo = iio.device_find_channel(phy_, "altvoltage1", true))
			iio.channel_attr_write_longlong(lo, "powerdown", 1);
	}
	if (buf_)
		iio.buffer_destroy(buf_);
	iio.context_destroy(ctx_);
	ctx_ = phy_ = dds_ = buf_ = nullptr;
	ptt_ = false;
	capacity_ = 0;
}
