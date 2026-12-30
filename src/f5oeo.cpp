/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "f5oeo.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define close_socket closesocket
#define MSG_NOSIGNAL 0
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_t;
#define INVALID_SOCKET (-1)
#define close_socket ::close
#endif

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

static const int MQTT_PORT = 1883;
static const double MAX_ATTENUATION = -89.75;

/* ---- MQTT 3.1.1, only what is needed here ------------------------------ */

class MqttClient {
public:
	~MqttClient() { close(false); }

	/* The broker sends the will if we vanish without saying goodbye */
	bool open(const std::string &host, const std::string &subscribe, const std::string &will_topic = "",
		  const std::string &will = "")
	{
#ifdef _WIN32
		WSADATA wsa;
		WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
		if (!connect_tcp(host))
			return false;
		std::string p;
		put_string(p, "MQTT");
		p += (char)4;                                            /* 3.1.1 */
		p += (char)(will_topic.empty() ? 0x02 : 0x02 | 0x04 | 0x08); /* clean session, will at QoS 1 */
		p += (char)0;
		p += (char)KEEPALIVE_S;
		put_string(p, ""); /* the broker chooses a client name */
		if (!will_topic.empty()) {
			put_string(p, will_topic);
			put_string(p, will);
		}
		if (!send_packet(0x10, p))
			return false;
		last_rx_ = Clock::now();
		reader_ = std::thread([this] { read_loop(); });
		{
			std::unique_lock<std::mutex> g(lock_);
			cv_.wait_for(g, milliseconds(3000), [this] { return connack_ >= 0 || lost_; });
			if (connack_ != 0)
				return false;
		}
		return this->subscribe(subscribe);
	}

	bool subscribe(const std::string &topics)
	{
		std::string p;
		const uint16_t id = next_id();
		p += (char)(id >> 8);
		p += (char)(id & 0xFF);
		put_string(p, topics);
		p += (char)0; /* QoS */
		return send_packet(0x82, p);
	}

	bool publish(const std::string &topic, const std::string &value)
	{
		if (value.empty()) /* the firmware would crash on it */
			return false;
		std::string p;
		put_string(p, topic);
		const uint16_t id = next_id();
		p += (char)(id >> 8);
		p += (char)(id & 0xFF);
		p += value;
		return send_packet(0x32, p); /* QoS 1 */
	}

	void forget(const std::string &topic)
	{
		std::lock_guard<std::mutex> g(lock_);
		values_.erase(topic);
	}

	/* Until ok() is true for the topics received, or time, contact or patience runs out */
	bool wait(int ms, const std::function<bool(const std::map<std::string, std::string> &)> &ok,
		  const std::atomic<bool> *stop)
	{
		const auto end = Clock::now() + milliseconds(ms);
		std::unique_lock<std::mutex> g(lock_);
		while (!ok(values_)) {
			if (lost_ || (stop && *stop) || Clock::now() >= end)
				return false;
			cv_.wait_for(g, milliseconds(50));
		}
		return true;
	}

	bool lost() const { return lost_; }
	const std::string &address() const { return address_; }

	void close(bool goodbye)
	{
		if (goodbye && !lost_)
			send_packet(0xE0, "");
		quit_ = true;
		if (reader_.joinable())
			reader_.join();
		if (sock_ != INVALID_SOCKET)
			close_socket(sock_);
		sock_ = INVALID_SOCKET;
	}

private:
	static const int KEEPALIVE_S = 4; /* the broker gives up after 1.5 times this */

	static void put_string(std::string &p, const std::string &s)
	{
		p += (char)(s.size() >> 8);
		p += (char)(s.size() & 0xFF);
		p += s;
	}

	uint16_t next_id()
	{
		uint16_t id = ++id_;
		return id ? id : ++id_;
	}

	bool connect_tcp(const std::string &host)
	{
		struct addrinfo hints = {}, *ai = nullptr;
		hints.ai_family = AF_INET; /* the firmware's stream input is IPv4 only */
		hints.ai_socktype = SOCK_STREAM;
		if (getaddrinfo(host.c_str(), std::to_string(MQTT_PORT).c_str(), &hints, &ai) || !ai)
			return false;
		sock_ = socket(AF_INET, SOCK_STREAM, 0);
		if (sock_ == INVALID_SOCKET) {
			freeaddrinfo(ai);
			return false;
		}
		set_blocking(false);
		::connect(sock_, ai->ai_addr, (int)ai->ai_addrlen);
		char text[64] = "";
		getnameinfo(ai->ai_addr, (int)ai->ai_addrlen, text, sizeof(text), nullptr, 0, NI_NUMERICHOST);
		address_ = text;
		freeaddrinfo(ai);
		fd_set w, e;
		FD_ZERO(&w);
		FD_ZERO(&e);
		FD_SET(sock_, &w);
		FD_SET(sock_, &e);
		struct timeval tv = {3, 0};
		int error = 0;
		socklen_t len = sizeof(error);
		if (select((int)sock_ + 1, nullptr, &w, &e, &tv) <= 0 || !FD_ISSET(sock_, &w) ||
		    getsockopt(sock_, SOL_SOCKET, SO_ERROR, (char *)&error, &len) || error)
			return false;
		set_blocking(true);
#ifdef _WIN32
		DWORD t = 2000;
#else
		struct timeval t = {2, 0};
#endif
		setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO, (const char *)&t, sizeof(t));
		int one = 1;
		setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
		return true;
	}

	void set_blocking(bool on)
	{
#ifdef _WIN32
		u_long v = on ? 0 : 1;
		ioctlsocket(sock_, FIONBIO, &v);
#else
		const int f = fcntl(sock_, F_GETFL, 0);
		fcntl(sock_, F_SETFL, on ? f & ~O_NONBLOCK : f | O_NONBLOCK);
#endif
	}

	bool send_packet(int type, const std::string &body)
	{
		std::string p(1, (char)type);
		size_t n = body.size();
		do {
			p += (char)((n & 0x7F) | (n > 0x7F ? 0x80 : 0));
			n >>= 7;
		} while (n);
		p += body;
		std::lock_guard<std::mutex> g(send_lock_);
		if (lost_ || sock_ == INVALID_SOCKET)
			return false;
		for (size_t done = 0; done < p.size();) {
			const int r = (int)::send(sock_, p.data() + done, (int)(p.size() - done), MSG_NOSIGNAL);
			if (r <= 0) {
				set_lost();
				return false;
			}
			done += (size_t)r;
		}
		return true;
	}

	void set_lost()
	{
		lost_ = true;
		cv_.notify_all();
	}

	void read_loop()
	{
		std::string in;
		auto next_ping = Clock::now() + milliseconds(1000);
		while (!quit_ && !lost_) {
			fd_set r;
			FD_ZERO(&r);
			FD_SET(sock_, &r);
			struct timeval tv = {0, 100000};
			const int ready = select((int)sock_ + 1, &r, nullptr, nullptr, &tv);
			if (ready > 0) {
				char buf[4096];
				const int n = (int)recv(sock_, buf, sizeof(buf), 0);
				if (n <= 0) {
					set_lost();
					break;
				}
				last_rx_ = Clock::now();
				in.append(buf, (size_t)n);
				while (take_packet(in)) {
				}
			}
			const auto now = Clock::now();
			if (now >= next_ping) {
				next_ping = now + milliseconds(1000);
				send_packet(0xC0, "");
			}
			if (now - last_rx_ > milliseconds(5000))
				set_lost();
		}
	}

	bool take_packet(std::string &in)
	{
		size_t len = 0, head = 1;
		for (int shift = 0;; shift += 7) {
			if (in.size() <= head)
				return false;
			const uint8_t b = (uint8_t)in[head++];
			len |= (size_t)(b & 0x7F) << shift;
			if (!(b & 0x80))
				break;
			if (shift == 21) { /* not MQTT */
				set_lost();
				return false;
			}
		}
		if (in.size() < head + len)
			return false;
		const int type = (uint8_t)in[0] >> 4, qos = ((uint8_t)in[0] >> 1) & 3;
		const std::string p = in.substr(head, len);
		in.erase(0, head + len);
		std::lock_guard<std::mutex> g(lock_);
		if (type == 2 && p.size() >= 2) {
			connack_ = (uint8_t)p[1];
		} else if (type == 3 && p.size() >= 2) {
			const size_t n = (size_t)(uint8_t)p[0] << 8 | (uint8_t)p[1], at = 2 + n + (qos ? 2 : 0);
			if (at <= p.size())
				values_[p.substr(2, n)] = std::string(p.substr(at).c_str()); /* some end in a zero */
		}
		cv_.notify_all();
		return true;
	}

	socket_t sock_ = INVALID_SOCKET;
	std::string address_;
	std::thread reader_;
	std::mutex lock_, send_lock_;
	std::condition_variable cv_;
	std::map<std::string, std::string> values_;
	std::atomic<bool> quit_{false}, lost_{false};
	std::atomic<uint16_t> id_{1};
	int connack_ = -1;
	Clock::time_point last_rx_;
};

/* ---- helpers ----------------------------------------------------------- */

static std::string number(double v, int digits)
{
	/* Not printf: its decimal comma or point follows the locale */
	const long long scale = digits == 2 ? 100 : 1, n = std::llround(std::fabs(v) * (double)scale);
	std::string s = (v < 0 && n ? "-" : "") + std::to_string(n / scale);
	if (digits == 2 && n % scale)
		s += "." + std::to_string(n % scale / 10) + std::to_string(n % scale % 10);
	return s;
}

static double to_number(const std::string &s)
{
	size_t i = 0;
	const bool neg = !s.empty() && s[0] == '-';
	if (neg)
		i++;
	if (i >= s.size() || s[i] < '0' || s[i] > '9')
		return NAN;
	double v = 0, unit = 1;
	bool point = false;
	for (; i < s.size(); i++) {
		if (s[i] == '.' && !point) {
			point = true;
		} else if (s[i] >= '0' && s[i] <= '9') {
			v = v * 10 + (s[i] - '0');
			unit *= point ? 10 : 1;
		} else {
			break;
		}
	}
	return (neg ? -v : v) / unit;
}

static std::function<bool(const std::string &)> around(double want, double tolerance)
{
	return [=](const std::string &s) { return std::fabs(to_number(s) - want) <= tolerance; };
}

static bool same_call(const std::string &a, const std::string &b)
{
	auto up = [](char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; };
	return a.size() == b.size() &&
	       std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return up(x) == up(y); });
}

static const char PREFIX[] = "dt/pluto/", VERSION_KEY[] = "/system/version";

/* The callsign stored in the Pluto, from the topic of its version message */
static bool find_call(MqttClient &m, const std::atomic<bool> *stop, std::string &call, std::string &version)
{
	return m.wait(
		4000,
		[&](const std::map<std::string, std::string> &v) {
			const size_t a = strlen(PREFIX), b = strlen(VERSION_KEY);
			for (auto &kv : v) {
				const std::string &t = kv.first;
				if (t.size() > a + b && !t.compare(0, a, PREFIX) && !t.compare(t.size() - b, b, VERSION_KEY)) {
					call = t.substr(a, t.size() - a - b);
					version = kv.second;
					return true;
				}
			}
			return false;
		},
		stop);
}

/* ---- the transmitter --------------------------------------------------- */

F5oeoTx::F5oeoTx(const std::atomic<bool> &stop) : stop_(stop) {}

F5oeoTx::~F5oeoTx()
{
	std::string ignored;
	close(ignored);
}

std::string F5oeoTx::firmware_callsign(const std::string &callsign)
{
	std::string s;
	for (char c : callsign) {
		if (c == ' ' && s.empty())
			continue;
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '/' || c == '-'))
			break;
		s += c;
	}
	return s;
}

std::string F5oeoTx::store_callsign(const std::string &host, const std::string &callsign)
{
	const std::string want = firmware_callsign(callsign);
	if (want.empty())
		return "Enter your callsign first.";
	MqttClient m;
	std::string call, version;
	if (!m.open(host, "dt/pluto/#") || !find_call(m, nullptr, call, version))
		return "No Pluto with F5OEO PlutoDVB2 firmware answers at " + host + ".";
	if (call == want) {
		m.close(true);
		return "The Pluto already has the callsign " + call + ".";
	}
	/* The Tezuka firmware ignores PlutoDVB2's command and has its own, which PlutoDVB2
	 * ignores. It repeats the callsign at once, and from then on reports every 2 s
	 * what is really stored. It does not restart by itself. */
	const std::string stored = "state/operator/callsign";
	const auto is_stored = [&](const std::map<std::string, std::string> &v) {
		auto i = v.find(stored);
		return i != v.end() && i->second == want;
	};
	m.subscribe("state/main/#");
	m.subscribe(stored);
	m.publish("cmd/operator/callsign", want);
	bool sent = m.wait(3000, is_stored, nullptr);
	if (sent) {
		m.forget(stored);
		sent = m.wait(10000, is_stored, nullptr) && m.publish("cmd/system/reboot", "1");
	} else if (!m.wait(0, [](const std::map<std::string, std::string> &v) {
			   auto i = v.lower_bound("state/");
			   return i != v.end() && !i->first.compare(0, 6, "state/");
		   }, nullptr)) {
		sent = m.publish("cmd/pluto/call", want);
	} else if (want.find('/') != std::string::npos) {
		return "The Tezuka firmware does not accept a callsign with \"/\". Enter it without.";
	}
	if (!sent && !m.lost())
		return "The Tezuka firmware did not store the callsign. Set it in its Dashboard and restart it.";
	m.close(true);
	return sent ? "The Pluto now stores the callsign " + want + " and restarts. Wait about half a minute."
		    : "Lost contact with the Pluto.";
}

bool F5oeoTx::connect(const std::string &host, std::string &err)
{
	/* If OBS or the network fails, the broker, which runs on the Pluto,
	 * switches the transmitter and PTT off for us. */
	mqtt_.reset(new MqttClient);
	if (mqtt_->open(host, PREFIX + call_ + "/#", "cmd/pluto/" + call_ + "/tx/mute", "1"))
		return true;
	err = "Lost contact with the Pluto at " + host + ".";
	return false;
}

void F5oeoTx::command(const char *key, const std::string &value)
{
	mqtt_->forget(PREFIX + call_ + "/" + key);
	mqtt_->publish("cmd/pluto/" + call_ + "/" + key, value);
}

bool F5oeoTx::confirm(const char *key, const Check &ok, int ms, bool stoppable)
{
	const std::string topic = PREFIX + call_ + "/" + key;
	return mqtt_->wait(
		ms,
		[&](const std::map<std::string, std::string> &v) {
			auto i = v.find(topic);
			return i != v.end() && ok(i->second);
		},
		stoppable ? &stop_ : nullptr);
}

bool F5oeoTx::set(const char *key, const std::string &value, const Check &ok, std::string &err, int ms)
{
	command(key, value);
	if (confirm(key, ok, ms))
		return true;
	err = std::string(mqtt_->lost() ? "Lost contact with the Pluto while setting " : "The Pluto did not confirm ") + key +
	      " = " + value + ".";
	return false;
}

bool F5oeoTx::set(const char *key, const std::string &value, std::string &err)
{
	return set(key, value, [&](const std::string &s) { return s == value; }, err);
}

bool F5oeoTx::open(const Config &cfg, std::string &err)
{
	{
		MqttClient m;
		if (!m.open(cfg.host, "dt/pluto/#")) {
			err = "No F5OEO PlutoDVB2 firmware at " + cfg.host + " (no answer on MQTT port 1883). "
			      "Check the address, or choose the standard firmware.";
			return false;
		}
		if (!find_call(m, &stop_, call_, version_)) {
			err = "The device at " + cfg.host + " does not report F5OEO PlutoDVB2 firmware. "
			      "If it has just been switched on, wait a little.";
			return false;
		}
		address_ = m.address();
		m.close(true);
	}
	const std::string want = firmware_callsign(cfg.callsign);
	if (!same_call(want, call_)) {
		err = "The Pluto would send the callsign \"" + call_ + "\", which is stored in it, instead of \"" + want +
		      "\". Press \"Store callsign in the Pluto\".";
		return false;
	}
	if (!connect(cfg.host, err))
		return false;
	armed_ = true;

	/* Silence first: tuning and changing the rate must not be radiated */
	if (!set("tx/gain", number(MAX_ATTENUATION, 2), around(MAX_ATTENUATION, 0.3), err) || !set("tx/mute", "1", err) ||
	    !set("tx/stream/mode", "pass", err))
		return false;

	std::string fec = cfg.fec, constel = cfg.modulation == "8PSK" ? "8psk" : "qpsk";
	if (cfg.dvbs && fec == "7/8")
		fec = "8/9"; /* the firmware does not know 7/8 by name, but makes it from this */
	const std::pair<const char *, std::string> plain[] = {
		{"tx/dvbs2/fecmode", "fixed"},
		{"tx/dvbs2/gainvariable", "0"},
		{"tx/dvbs2/firfilter", "0"}, /* roll-off 0.20 */
		/* Never tx/dvbs2/digitalgain: it writes to the FPGA modulator, and
		 * unless that is running the whole Pluto hangs and restarts. */
		{"tx/dvbs2/constel", constel},
		{"tx/dvbs2/fec", fec},
		{"tx/dvbs2/frame", cfg.short_frames ? "short" : "long"},
		{"tx/dvbs2/pilots", cfg.pilots ? "1" : "0"},
		{"tx/stream/run", "1"},
	};
	for (auto &c : plain)
		if (!set(c.first, c.second, err))
			return false;

	/* The radio follows at four times the symbol rate */
	mqtt_->forget(PREFIX + call_ + "/tx/finalsr");
	if (!set("tx/dvbs2/sr", std::to_string(cfg.symbol_rate), around(cfg.symbol_rate, 1), err))
		return false;
	if (!confirm("tx/finalsr", around(4.0 * cfg.symbol_rate, 4), 5000)) {
		err = "The Pluto did not accept the symbol rate.";
		return false;
	}
	/* The firmware keeps frequencies in single precision: up to 256 Hz off */
	if (!set("tx/frequency", number(cfg.freq_hz, 0), around(cfg.freq_hz, 600), err))
		return false;

	/* It listens on a multicast address until told otherwise. It opens another
	 * socket each time without closing the last, so only if needed. */
	const std::string input = address_ + ":" + std::to_string(cfg.ts_port);
	if (!set("tx/dvbs2/tssourcemode", "0", err))
		return false;
	if (!confirm("tx/dvbs2/tssourceaddress", [](const std::string &) { return true; }, 3000)) {
		err = "The Pluto does not report its transport stream input.";
		return false;
	}
	if (!confirm("tx/dvbs2/tssourceaddress", [&](const std::string &s) { return s == input; }, 0) &&
	    !set("tx/dvbs2/tssourceaddress", input, err))
		return false;

	mode_ = cfg.dvbs ? "dvbs" : "dvbs2-ts";
	/* After DVB-S its DVB-S2 modulator stalls the first few times, and it goes
	 * back to "pass" within about 2 seconds. Found on a Pluto+ with 0.5.16.7.
	 * Watch it for longer than that, still switched off, and try again. */
	for (int i = 0; i < 8; i++) {
		if (!set("tx/stream/mode", mode_, err))
			return false;
		/* In the Tezuka firmware "mute" also pauses the modulator, and changing the
		 * mode mutes it. Our stream would then wait in its queue and go out late, and
		 * a modulator that stalls would not be noticed here. So let it run, still
		 * switched off. For PlutoDVB2 this changes nothing. */
		if (!set("tx/mute", "1", err) || !set("tx/stream/run", "1", err))
			return false;
		if (!confirm("tx/stream/mode", [&](const std::string &s) { return s != mode_; }, 2500))
			return !stop_ && !mqtt_->lost();
		if (!set("tx/stream/mode", "pass", err))
			return false;
	}
	err = "The Pluto's modulator does not start. Restart the Pluto.";
	return false;
}

bool F5oeoTx::key(double gain_db, std::string &err)
{
	/* A fresh report: it falls back to "pass" if the modulator did not start */
	mqtt_->forget(PREFIX + call_ + "/tx/stream/mode");
	if (!confirm("tx/stream/mode", [&](const std::string &s) { return s == mode_; }, 3000)) {
		err = "The Pluto's modulator did not start.";
		return false;
	}
	gain_db = std::max(MAX_ATTENUATION, std::min(0.0, gain_db));
	if (stop_ || abandon_)
		return false;
	if (!set("tx/mute", "0", err) || !set("tx/gain", number(gain_db, 2), around(gain_db, 0.3), err))
		return false;
	keyed_ = true;
	return true;
}

void F5oeoTx::set_gain(double gain_db)
{
	command("tx/gain", number(std::max(MAX_ATTENUATION, std::min(0.0, gain_db)), 2));
}

bool F5oeoTx::healthy(std::string &err)
{
	if (mqtt_->lost()) {
		err = "Lost contact with the Pluto. Its firmware should switch the transmitter off by itself: check that it did.";
		return false;
	}
	/* A missing report is not a wrong one */
	auto wrong = [&](const char *key, const std::string &want) {
		return confirm(key, [&](const std::string &s) { return s != want; }, 0);
	};
	if (wrong("tx/stream/mode", mode_)) {
		err = "The Pluto stopped modulating, or another program changed its mode.";
		return false;
	}
	if (keyed_ && wrong("tx/mute", "0")) {
		err = "Another program switched the Pluto's transmitter off.";
		return false;
	}
	return true;
}

bool F5oeoTx::close(std::string &err)
{
	if (!armed_)
		return true;
	armed_ = false;
	bool off = false;
	/* If the connection is broken, new ones for a while: it may come back */
	const auto end = Clock::now() + milliseconds(8000);
	for (int i = 0; !off && (i < 2 || Clock::now() < end); i++) {
		std::string ignored;
		if ((i || mqtt_->lost()) && !connect(address_, ignored)) {
			std::this_thread::sleep_for(milliseconds(300));
			continue;
		}
		command("tx/gain", number(MAX_ATTENUATION, 2));
		confirm("tx/gain", around(MAX_ATTENUATION, 0.3), 1000, false);
		command("tx/mute", "1"); /* PTT follows it */
		off = confirm("tx/mute", [](const std::string &s) { return s == "1"; }, 2000, false);
	}
	if (off)
		command("tx/stream/mode", "pass");
	mqtt_->close(off); /* without a goodbye the broker still sends the will */
	keyed_ = false;
	if (!off)
		err = "The Pluto did not confirm that its transmitter is off. Switch off the amplifier and check.";
	return off;
}
