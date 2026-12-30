/*
 * What the transmit loop needs from a radio that takes I/Q samples. A new one is a
 * class derived from RadioTx, and a line in the table and in create_radio(), both in
 * radio.cpp.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

/* Facts the settings window and the checks before a start need */
struct RadioInfo {
	const char *mode; /* value of the setting "mode" */
	const char *name; /* in messages: "The <name> would need ..." */
	double min_mhz, max_mhz;
	double min_db; /* lowest output level; 0 is the maximum */
	double step_db;
	bool iq; /* we modulate, through RadioTx. Otherwise the device does */
	struct Gap {
		double from, to;
	} gaps[2] = {}; /* MHz in its range that it cannot do */
	bool covers(double mhz) const;
};
/* Null for the modes that write files */
const RadioInfo *radio_info(const std::string &mode);

class RadioTx {
public:
	struct Config {
		std::string address; /* Pluto: auto, usb:, ip:... others: serial number or empty; Muntjac: also a port */
		double freq_hz = 0;
		int symbol_rate = 0;
		long long sample_rate = 0;
		size_t buffer_samples = 0;
		bool ptt = false; /* Pluto: GPO0, LimeSDR Mini: GPIO0 */
		bool amp = false; /* HackRF: the RF amplifier */
		/* Muntjac, which is told what its symbols are. fec as in dvbs2::ModCod::rate */
		bool psk8 = false, short_frames = false, pilots = false;
		int fec = 0;
		std::string library_dir; /* extra place to look for the library */
	};
	virtual ~RadioTx() = default;
	/* 1: it shapes the pulses itself. write() then gets the symbols as points, one whole
	 * DVB-S2 frame at a time */
	virtual int samples_per_symbol(int symbol_rate) const = 0;
	/* Configures the radio with the lowest possible output. */
	virtual bool open(const Config &cfg, std::string &err) = 0;
	/* Blocks until the radio has room. count is I/Q pairs = buffer_samples */
	virtual bool write(const int16_t *iq, size_t count, std::string &err) = 0;
	/* True once what was written has reached the DAC: key() may follow */
	virtual bool signal_present() const = 0;
	/* PTT on, then the output level in dB, 0 is maximum */
	virtual bool key(double gain_db, std::string &err) = 0;
	virtual bool set_gain(double gain_db) = 0;
	/* Lowest output, PTT off, RF off, disconnect. Also called by destructors */
	virtual void close() = 0;
	/* Interruptions of the signal so far, if the radio can tell */
	virtual uint64_t gaps() { return 0; }
	/* The device that was opened, and the library in use, for the log */
	virtual std::string device() const = 0;
	virtual std::string library() const = 0;
};

/* mode as in RadioInfo. Null if that is not a radio that takes samples */
std::unique_ptr<RadioTx> create_radio(const std::string &mode);
