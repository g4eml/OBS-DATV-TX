/*
 * ADALM-Pluto transmitter. libiio (0.x or 1.x) is loaded at run time, so
 * the plugin itself has no link dependency on it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

class PlutoTx {
public:
	struct Config {
		std::string uri = "auto"; /* auto, usb:, ip:192.168.2.1 ... */
		double freq_hz = 0;
		long long sample_rate = 0;
		long long rf_bandwidth = 0;
		size_t buffer_samples = 0;
		bool gpo0_ptt = false;
		std::string libiio_dir; /* extra place to look for the library */
	};
	~PlutoTx() { close(); }
	/* Configures the radio with the output fully attenuated. */
	bool open(const Config &cfg, std::string &err);
	/* Blocks until the radio has room. count is I/Q pairs = buffer_samples */
	bool write(const int16_t *iq, size_t count, std::string &err);
	/* PTT on, then output gain in dB, 0 is maximum */
	bool key(double gain_db, std::string &err);
	bool set_gain(double gain_db);
	/* Full attenuation, PTT off, LO off, disconnect */
	void close();
	const std::string &uri() const { return uri_; }
	/* Version and file of the loaded libiio, for the log */
	static std::string library();

private:
	void *ctx_ = nullptr, *phy_ = nullptr, *dds_ = nullptr, *buf_ = nullptr;
	Config cfg_;
	std::string uri_;
	bool ptt_ = false;
	size_t capacity_ = 0;
};
