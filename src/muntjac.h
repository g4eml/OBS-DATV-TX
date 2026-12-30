/*
 * Muntjac SDR (G4EWJ): RP2040 and AT86RF215, on a USB serial port. It takes the DVB-S2
 * symbols of complete frames, not samples, and does the pulse shaping itself.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "radio.h"
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace muntjac {

/* 0 dB, the highest setting that Portsdown offers. The chip goes to 31, distorted */
static const int MAX_POWER = 20;
/* Fixed in the firmware */
static const int ROLLOFF_PCT = 35;

/* The rate it really transmits: 333 is a third of 1000 */
double symbol_rate(int ks);
/* Why it cannot transmit this, or empty */
std::string unsupported(int ks, bool dvbs, bool psk8);
/* A frame of symbols (0 to 3, or 0 to 7) as the bytes for the USB port */
void pack_frame(const uint8_t *symbols, size_t count, bool psk8, std::vector<uint8_t> &out);

} // namespace muntjac

class SerialPort {
public:
	~SerialPort() { close(); }
	/* The ports with the USB identity of a Raspberry Pi Pico, which the Muntjac has */
	static std::vector<std::string> candidates();
	bool open(const std::string &name);
	void close();
	bool is_open() const { return handle_ != -1; }
	/* Both return at once or after a few milliseconds. Bytes done, -1: port is gone */
	int read(char *p, size_t n);
	int write(const uint8_t *p, size_t n);

private:
	intptr_t handle_ = -1;
};

class MuntjacTx : public RadioTx {
public:
	~MuntjacTx() override { close(); }
	/* 1: write() takes the symbols themselves, one whole frame at a time */
	int samples_per_symbol(int) const override { return 1; }
	bool open(const Config &cfg, std::string &err) override;
	bool write(const int16_t *iq, size_t count, std::string &err) override;
	bool signal_present() const override { return transmitting_; }
	/* There is no PTT output */
	bool key(double gain_db, std::string &err) override;
	bool set_gain(double gain_db) override;
	void close() override;
	uint64_t gaps() override { return gaps_; }
	std::string device() const override { return "Muntjac " + serial_ + " on " + port_name_ + ", firmware " + version_ + calibration_; }
	std::string library() const override { return ""; }

private:
	using Clock = std::chrono::steady_clock;
	bool identify();
	bool send(const std::vector<uint8_t> &data, int timeout_ms);
	bool send_settings();
	void append_settings(std::vector<uint8_t> &out);
	bool poll();
	void on_message(const std::string &line);
	void load_calibration(const std::string &dir);

	SerialPort port_;
	Config cfg_;
	std::string port_name_, serial_, version_, calibration_;
	std::string input_, fault_;
	int band_ = 0; /* 0: below 1100 MHz, 1: 2.4 GHz */
	int power_ = 0, sent_power_ = 0;
	uint32_t sequence_ = 0;
	bool configured_ = false;   /* it has our settings, and gets symbols */
	bool transmitting_ = false; /* it has said so */
	bool holdoff_ = false;      /* it wants silence on USB before anything else */
	bool stopped_ = false;
	bool was_on_ = false;       /* already when we came */
	uint64_t gaps_ = 0;
	int failed_starts_ = 0;
	Clock::time_point next_frame_{}, next_settings_{}, waiting_since_{};
	Clock::duration frame_time_{};
	std::vector<uint8_t> symbols_, out_;
	int8_t leak_[32][2]; /* carrier suppression by power, -1: not known */
};
