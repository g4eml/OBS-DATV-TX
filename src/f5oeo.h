/*
 * Controls a Pluto with the F5OEO PlutoDVB2 firmware through the MQTT broker
 * that runs on it. The firmware modulates; the transport stream goes there by
 * UDP. Every step is checked against the status the firmware reports.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>

class MqttClient;

class F5oeoTx {
public:
	struct Config {
		std::string host;
		int ts_port = 8282;
		double freq_hz = 0;
		int symbol_rate = 0;
		bool dvbs = false;
		std::string fec, modulation; /* "3/4", "QPSK" */
		bool short_frames = false, pilots = false;
		std::string callsign; /* the firmware sends its own, so it must match */
	};
	explicit F5oeoTx(const std::atomic<bool> &stop);
	~F5oeoTx();
	/* Silences the transmitter, then sets everything up. Still off after it. */
	bool open(const Config &cfg, std::string &err);
	/* Transmitter and PTT on, then the level in dB, 0 is maximum. The stream
	 * must be running. Blocks until confirmed: call it from another thread. */
	bool key(double gain_db, std::string &err);
	void set_gain(double gain_db);
	/* A key() that has not switched on yet must not do so any more */
	void abandon() { abandon_ = true; }
	/* False if contact is lost or something else changed the transmitter */
	bool healthy(std::string &err);
	/* Attenuate, switch off, disconnect. False if that was not confirmed */
	bool close(std::string &err);
	/* Numeric address of the Pluto, valid after open() */
	const std::string &address() const { return address_; }
	const std::string &version() const { return version_; }

	/* The part of a callsign that the firmware can hold: the first word */
	static std::string firmware_callsign(const std::string &callsign);
	/* Stores the callsign in the Pluto, which restarts. Returns a message */
	static std::string store_callsign(const std::string &host, const std::string &callsign);

private:
	using Check = std::function<bool(const std::string &)>;
	bool connect(const std::string &host, std::string &err);
	void command(const char *key, const std::string &value);
	bool confirm(const char *key, const Check &ok, int ms, bool stoppable = true);
	bool set(const char *key, const std::string &value, const Check &ok, std::string &err, int ms = 3000);
	bool set(const char *key, const std::string &value, std::string &err);

	const std::atomic<bool> &stop_;
	std::unique_ptr<MqttClient> mqtt_;
	std::string call_, address_, version_, mode_;
	bool armed_ = false; /* we have taken over the transmitter */
	std::atomic<bool> keyed_{false}, abandon_{false};
};
