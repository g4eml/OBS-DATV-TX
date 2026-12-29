/*
 * LimeSDR Mini transmitter. LimeSuite is loaded at run time, so the plugin itself
 * has no link dependency on it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "radio.h"
#include <atomic>
#include <chrono>

/* LMS_* structures, with the layout of LimeSuite.h */
struct LimeStream {
	size_t handle;
	bool is_tx;
	uint32_t channel, fifo_size;
	float throughput_vs_latency;
	int data_format, link_format;
};

class LimeTx : public RadioTx {
public:
	~LimeTx() override { close(); }
	int samples_per_symbol(int symbol_rate) const override;
	bool open(const Config &cfg, std::string &err) override;
	bool write(const int16_t *iq, size_t count, std::string &err) override;
	bool signal_present() const override;
	/* PTT is GPIO0 */
	bool key(double gain_db, std::string &err) override;
	bool set_gain(double gain_db) override;
	/* Most attenuation, PTT off, transmitter off, disconnect */
	void close() override;
	uint64_t gaps() override { return gaps_; }
	std::string device() const override { return device_; }
	std::string library() const override;

private:
	bool find(std::string &err);
	bool find_with_library(bool &any, std::string &err);
	bool set_up(std::string &err);
	bool set_loss(int loss);
	bool stiffen_pll();
	bool set_ptt(bool on);

	void *dev_ = nullptr;
	Config cfg_;
	std::string device_;
	LimeStream stream_ = {};
	bool streaming_ = false;
	uint16_t pad_ = 0;       /* the pad register without its loss */
	uint64_t written_ = 0;   /* samples */
	uint64_t waiting_ = 0;   /* samples in LimeSuite after the last write */
	size_t usb_queue_ = 0;   /* samples that can be under way after that */
	uint64_t gaps_ = 0;
	std::chrono::steady_clock::time_point last_write_{};
};
