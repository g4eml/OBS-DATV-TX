/*
 * ADALM-Pluto transmitter. libiio (0.x or 1.x) is loaded at run time, so
 * the plugin itself has no link dependency on it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "radio.h"

class PlutoTx : public RadioTx {
public:
	~PlutoTx() override { close(); }
	int samples_per_symbol(int symbol_rate) const override;
	bool open(const Config &cfg, std::string &err) override;
	bool write(const int16_t *iq, size_t count, std::string &err) override;
	bool signal_present() const override { return writes_ >= 3; }
	bool key(double gain_db, std::string &err) override;
	bool set_gain(double gain_db) override;
	/* Full attenuation, PTT off, LO off, disconnect */
	void close() override;
	std::string device() const override { return "Pluto at " + uri_ + found_; }
	std::string library() const override;

private:
	void *ctx_ = nullptr, *phy_ = nullptr, *dds_ = nullptr, *buf_ = nullptr;
	Config cfg_;
	std::string uri_, found_;
	bool ptt_ = false;
	size_t capacity_ = 0;
	uint64_t writes_ = 0;
};
