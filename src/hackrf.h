/*
 * HackRF One transmitter. libhackrf is loaded at run time, so the plugin itself
 * has no link dependency on it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "radio.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

class HackrfTx : public RadioTx {
public:
	~HackrfTx() override { close(); }
	int samples_per_symbol(int symbol_rate) const override;
	bool open(const Config &cfg, std::string &err) override;
	bool write(const int16_t *iq, size_t count, std::string &err) override;
	bool signal_present() const override;
	/* There is no PTT output */
	bool key(double gain_db, std::string &err) override;
	bool set_gain(double gain_db) override;
	/* Lowest gain, amplifier off, RF off, disconnect */
	void close() override;
	uint64_t gaps() override;
	std::string device() const override { return device_ + (resets_ ? " (had to be reset)" : ""); }
	std::string library() const override;

private:
	struct Transfer;
	static int on_transfer(Transfer *t);
	bool connect(int wait_ms, std::string &err);
	bool start(std::string &err);
	bool samples_flow();
	void disconnect(bool reset);
	bool silence();

	void *dev_ = nullptr;
	Config cfg_;
	std::string device_, serial_;
	bool initialised_ = false, started_ = false;
	int resets_ = 0;

	/* Samples on their way to the USB thread of libhackrf */
	std::mutex lock_;
	std::condition_variable room_;
	std::vector<int8_t> ring_;
	size_t read_ = 0, filled_ = 0; /* bytes */
	uint64_t transfers_ = 0;
	bool primed_ = false;          /* the ring was full once, samples flow */
	std::atomic<uint64_t> sent_{0}; /* bytes of signal handed to USB */
	std::atomic<uint64_t> host_gaps_{0};
	uint64_t device_gaps_ = 0;
	std::chrono::steady_clock::time_point next_check_{};
};
