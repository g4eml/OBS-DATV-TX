/*
 * Muntjac SDR. The protocol is that of muntjacsdr_dvb.c 1v0u by Brian Jordan, G4EWJ, in
 * github.com/davecrump/portsdown4 (GPL v3). What the firmware (1v0p) does with it was read
 * from its machine code.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "muntjac.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

using std::chrono::milliseconds;

/* ---- what goes over USB ------------------------------------------------ */

namespace muntjac {

/* Symbols are packed into bytes. ESCAPE announces a record, or a byte that could be taken
 * for something else. Three # in a row would start a menu for terminals. */
static const uint8_t ESCAPE = 0x5c, HASH = '#';
enum : uint8_t { SETTINGS = 2, END_OF_FILE = 0x84, STATUS_REQUEST = 0x86, BEGIN_FRAME = 0x88, END_FRAME = 0x89 };
static const uint8_t TX_ON = 0xc5;

struct SettingsRecord {
	uint8_t escape = ESCAPE, type = SETTINGS;
	uint16_t bytes_following = 65; /* size - 3, as in the original */
	uint8_t version = 1, stream = 0;
	uint8_t tx_on[2] = {};
	int32_t symbol_rate = 0; /* kS/s */
	uint32_t frequency[2] = {};
	uint32_t buffer_initial = 0, buffer_low = 0; /* 0: 512 ms and a twentieth of that */
	int8_t carriers[2] = {};
	int8_t dvb_type = 2; /* DVB-S2 */
	int8_t frame_type = 0, constellation = 0, fec = 0, pilots = 0, rolloff = 0;
	uint8_t spare0[4] = {};
	/* A change above interrupts the transmission, a change below does not */
	uint8_t spacer = 0;
	int8_t pause = 0;
	int8_t power[2] = {};
	uint32_t sequence = 0; /* the same twice is an error */
	int32_t dial_clicks = 0;
	int8_t leak_i[2] = {99, 99}, leak_q[2] = {99, 99}; /* 99: the chip's own calibration */
	int8_t spare1[4] = {};
	char magic[4] = {'M', 'J', 'A', 'C'};
	uint32_t crc = 0; /* not used */
};
static_assert(sizeof(SettingsRecord) == 68, "layout of mjsettings_record");
static_assert(offsetof(SettingsRecord, spacer) == 40 && offsetof(SettingsRecord, magic) == 60, "layout");

struct CommonRecord {
	uint8_t escape = ESCAPE, type;
	uint16_t bytes_following = 17;
	int32_t spare[2] = {};
	char magic[4] = {'M', 'J', 'A', 'C'};
	uint32_t crc = 0;
	explicit CommonRecord(uint8_t t) : type(t) {}
};
static_assert(sizeof(CommonRecord) == 20, "layout of common_record");

template<class T> static void append(std::vector<uint8_t> &out, const T &record)
{
	const auto *p = (const uint8_t *)&record;
	out.insert(out.end(), p, p + sizeof(record));
}

void pack_frame(const uint8_t *s, size_t count, bool psk8, std::vector<uint8_t> &out)
{
	append(out, CommonRecord(BEGIN_FRAME));
	const size_t per_byte = psk8 ? 2 : 4;
	const int bits = psk8 ? 4 : 2;
	size_t i = 0;
	for (; i + per_byte <= count; i += per_byte) {
		unsigned v = 0;
		for (size_t k = 0; k < per_byte; k++)
			v = v << bits | s[i + k];
		if (v == ESCAPE || v == HASH)
			out.push_back(ESCAPE);
		out.push_back((uint8_t)v);
	}
	if (count - i == 2) { /* QPSK: half a byte. The low bits 0 say so */
		out.push_back(ESCAPE);
		out.push_back((uint8_t)((s[i] << 2 | s[i + 1]) << 4));
	}
	append(out, CommonRecord(END_FRAME));
}

double symbol_rate(int ks)
{
	return ks == 333 ? 1e6 / 3 : ks * 1e3;
}

std::string unsupported(int ks, bool dvbs, bool psk8)
{
	if (dvbs)
		return "The Muntjac can only transmit DVB-S2, not DVB-S.";
	if (ks != 125 && ks != 250 && ks != 333 && ks != 500 && ks != 1000)
		return "The Muntjac can only transmit 125, 250, 333, 500 and 1000 kS/s.";
	if (psk8 && ks == 1000)
		return "The Muntjac can only transmit 8PSK up to 500 kS/s.";
	return "";
}

} // namespace muntjac

using namespace muntjac;

/* ---- serial port ------------------------------------------------------ */

#ifdef _WIN32

static std::string registry_text(HKEY key, const char *path, const char *name)
{
	char b[256];
	DWORD n = sizeof(b) - 1;
	if (RegGetValueA(key, path, name, RRF_RT_REG_SZ, nullptr, b, &n))
		return "";
	return b;
}

std::vector<std::string> SerialPort::candidates()
{
	/* Every port that a Pico ever had, and of those the ones that exist now */
	std::vector<std::string> present, found;
	HKEY key;
	if (!RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &key)) {
		char name[256], value[256];
		for (DWORD i = 0;; i++) {
			DWORD n = sizeof(name), v = sizeof(value) - 1, type = 0;
			if (RegEnumValueA(key, i, name, &n, nullptr, &type, (BYTE *)value, &v))
				break;
			value[v] = 0;
			if (type == REG_SZ)
				present.push_back(value);
		}
		RegCloseKey(key);
	}
	const char *usb = "SYSTEM\\CurrentControlSet\\Enum\\USB";
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, usb, 0, KEY_READ, &key))
		return found;
	char id[256], instance[256];
	for (DWORD i = 0; !RegEnumKeyA(key, i, id, sizeof(id)); i++) {
		if (_strnicmp(id, "VID_2E8A&PID_000A", 17))
			continue;
		HKEY device;
		if (RegOpenKeyExA(key, id, 0, KEY_READ, &device))
			continue;
		for (DWORD k = 0; !RegEnumKeyA(device, k, instance, sizeof(instance)); k++) {
			const std::string port = registry_text(device, (std::string(instance) + "\\Device Parameters").c_str(), "PortName");
			if (std::find(present.begin(), present.end(), port) != present.end() &&
			    std::find(found.begin(), found.end(), port) == found.end())
				found.push_back(port);
		}
		RegCloseKey(device);
	}
	RegCloseKey(key);
	return found;
}

bool SerialPort::open(const std::string &name)
{
	close();
	HANDLE h = CreateFileA(("\\\\.\\" + name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return false;
	DCB d = {};
	d.DCBlength = sizeof(d);
	COMMTIMEOUTS t = {};
	t.ReadIntervalTimeout = MAXDWORD; /* read() never waits */
	t.WriteTotalTimeoutConstant = 20;
	bool ok = GetCommState(h, &d);
	/* The speed means nothing on USB, except 1200: that starts the firmware update */
	d.BaudRate = 115200;
	d.ByteSize = 8;
	d.Parity = NOPARITY;
	d.StopBits = ONESTOPBIT;
	d.fBinary = TRUE;
	d.fOutxCtsFlow = d.fOutxDsrFlow = d.fDsrSensitivity = d.fOutX = d.fInX = d.fNull = d.fErrorChar = d.fAbortOnError = FALSE;
	d.fDtrControl = DTR_CONTROL_ENABLE; /* without it the Muntjac does not answer */
	d.fRtsControl = RTS_CONTROL_ENABLE;
	ok = ok && SetCommState(h, &d) && SetCommTimeouts(h, &t);
	if (!ok) {
		CloseHandle(h);
		return false;
	}
	PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
	handle_ = (intptr_t)h;
	return true;
}

void SerialPort::close()
{
	if (is_open())
		CloseHandle((HANDLE)handle_);
	handle_ = -1;
}

int SerialPort::read(char *p, size_t n)
{
	DWORD done = 0;
	return ReadFile((HANDLE)handle_, p, (DWORD)n, &done, nullptr) ? (int)done : -1;
}

int SerialPort::write(const uint8_t *p, size_t n)
{
	DWORD done = 0;
	return WriteFile((HANDLE)handle_, p, (DWORD)n, &done, nullptr) ? (int)done : -1;
}

#else

std::vector<std::string> SerialPort::candidates()
{
	std::vector<std::string> found;
	DIR *d = opendir("/sys/class/tty");
	if (!d)
		return found;
	auto id = [](const std::string &file) {
		char b[8] = {};
		if (FILE *f = fopen(file.c_str(), "r")) {
			if (!fgets(b, 5, f))
				b[0] = 0;
			fclose(f);
		}
		return std::string(b);
	};
	while (struct dirent *e = readdir(d)) {
		const std::string name = e->d_name, usb = "/sys/class/tty/" + name + "/device/../";
		if (name.compare(0, 6, "ttyACM") == 0 && id(usb + "idVendor") == "2e8a" && id(usb + "idProduct") == "000a")
			found.push_back("/dev/" + name);
	}
	closedir(d);
	std::sort(found.begin(), found.end());
	return found;
}

bool SerialPort::open(const std::string &name)
{
	close();
	const int fd = ::open(name.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct termios t;
	/* The speed means nothing on USB, except 1200: that starts the firmware update */
	bool ok = flock(fd, LOCK_EX | LOCK_NB) == 0 && tcgetattr(fd, &t) == 0;
	if (ok) {
		cfmakeraw(&t);
		cfsetspeed(&t, B115200);
		t.c_cflag |= CLOCAL | CREAD;
		ok = tcsetattr(fd, TCSANOW, &t) == 0;
	}
	if (!ok) {
		::close(fd);
		return false;
	}
	ioctl(fd, TIOCEXCL);
	tcflush(fd, TCIOFLUSH);
	handle_ = fd;
	return true;
}

void SerialPort::close()
{
	if (is_open()) {
		ioctl((int)handle_, TIOCNXCL);
		::close((int)handle_);
	}
	handle_ = -1;
}

int SerialPort::read(char *p, size_t n)
{
	const ssize_t r = ::read((int)handle_, p, n);
	if (r > 0)
		return (int)r;
	/* 0 is also the end of a port that was unplugged */
	struct pollfd f = {(int)handle_, POLLIN, 0};
	const bool gone = ::poll(&f, 1, 0) > 0 && (f.revents & (POLLHUP | POLLERR | POLLNVAL));
	return gone || (r < 0 && errno != EAGAIN && errno != EINTR) ? -1 : 0;
}

int SerialPort::write(const uint8_t *p, size_t n)
{
	struct pollfd f = {(int)handle_, POLLOUT, 0};
	if (::poll(&f, 1, 5) <= 0)
		return 0;
	const ssize_t r = ::write((int)handle_, p, n);
	return r >= 0 ? (int)r : errno == EAGAIN || errno == EINTR ? 0 : -1;
}

#endif

/* ---- radio ------------------------------------------------------------ */

static const char *LOST = "Lost contact with the Muntjac. Check the USB cable, or unplug it and plug it in again.";

/* Reading goes on while writing: the firmware waits if nobody takes its messages */
bool MuntjacTx::send(const std::vector<uint8_t> &data, int timeout_ms)
{
	const auto until = Clock::now() + milliseconds(timeout_ms);
	size_t at = 0;
	while (at < data.size()) {
		const int n = port_.write(data.data() + at, data.size() - at);
		if (n < 0 || !poll())
			return false;
		at += (size_t)n;
		if (at < data.size() && Clock::now() > until)
			return false;
	}
	return true;
}

/* Takes in what the Muntjac has said. False if the port is gone */
bool MuntjacTx::poll()
{
	char b[512];
	int n;
	while ((n = port_.read(b, sizeof(b))) > 0) {
		input_.append(b, (size_t)n);
		size_t end;
		while ((end = input_.find('\n')) != std::string::npos) {
			on_message(input_.substr(0, end));
			input_.erase(0, end + 1);
		}
		if (input_.size() > 4096) /* not a Muntjac */
			input_.clear();
	}
	return n == 0;
}

/* "[Muntjac4-1v0p:E46214B063533828 (NORMAL_STOP)]". Faults have * instead of the
 * brackets. Other lines are for people. */
void MuntjacTx::on_message(const std::string &line)
{
	static const std::string start = "[Muntjac4-";
	const size_t at = line.find(start);
	if (at == std::string::npos)
		return;
	const size_t v = at + start.size(), colon = line.find(':', v), space = line.find(' ', v);
	if (colon == std::string::npos || space == std::string::npos || colon > space)
		return;
	version_ = line.substr(v, colon - v);
	serial_ = line.substr(colon + 1, space - colon - 1);
	auto has = [&](const char *t) { return line.find(t, space) != std::string::npos; };

	if (has("(TX_STARTING")) {
		transmitting_ = true;
		failed_starts_ = 0;
	} else if (has("(STATUS,")) {
		was_on_ = has("(STATUS,1") || has("(STATUS,0,1");
	} else if (has("(NORMAL_STOP")) {
		transmitting_ = false;
		stopped_ = true;
	} else if (has("(BUFFER_LOW")) {
		next_frame_ -= frame_time_; /* its clock is faster than ours, or we were late */
	} else if (has("(HOLDOFF_ACTIVE")) {
		holdoff_ = true;
		transmitting_ = configured_ = false;
		waiting_since_ = Clock::now();
	} else if (has("(HOLDOFF_EXPIRED")) {
		holdoff_ = false;
	} else if (has("*UNDERFLOW") || has("_TIMEOUT*")) {
		/* It has switched its transmitter off, because we were too late. It takes a
		 * new start after a pause. */
		if (transmitting_)
			gaps_++;
		else if (++failed_starts_ > 3)
			fault_ = "The Muntjac does not start: it gets the signal too slowly. Try another USB port.";
		transmitting_ = configured_ = false;
		holdoff_ = true;
		waiting_since_ = Clock::now();
	} else if (has("*")) {
		const size_t from = line.find('*', space) + 1, to = line.find('*', from);
		fault_ = "The Muntjac stopped with the error " + line.substr(from, to == std::string::npos ? to : to - from) + ".";
		transmitting_ = configured_ = false;
	} else if (has("(BOOTED")) {
		if (configured_)
			fault_ = "The Muntjac has restarted. Check the USB cable.";
		transmitting_ = configured_ = false;
	}
}

/* After a crash it can be waiting for half a second without data, so there must be more
 * than that between two questions. */
bool MuntjacTx::identify()
{
	serial_.clear();
	std::vector<uint8_t> question;
	append(question, CommonRecord(STATUS_REQUEST));
	for (int attempt = 0; attempt < 4; attempt++) {
		if (!send(question, 200))
			return false;
		for (int ms = 0; ms < 700; ms += 10) {
			std::this_thread::sleep_for(milliseconds(10));
			if (!poll())
				return false;
			if (!serial_.empty())
				return true;
		}
	}
	return false;
}

bool MuntjacTx::open(const Config &cfg, std::string &err)
{
	close();
	cfg_ = cfg;
	band_ = cfg.freq_hz > 1.1e9 ? 1 : 0;
	power_ = 0;
	input_.clear();
	fault_.clear();
	gaps_ = 0;
	failed_starts_ = 0;
	configured_ = transmitting_ = holdoff_ = stopped_ = false;
	frame_time_ = std::chrono::duration_cast<Clock::duration>(
		std::chrono::duration<double>((double)cfg.buffer_samples / symbol_rate(cfg.symbol_rate / 1000)));

	std::string wanted = cfg.address;
	wanted.erase(0, wanted.find_first_not_of(" \t"));
	wanted.erase(wanted.find_last_not_of(" \t") + 1);
	std::string upper = wanted;
	for (char &c : upper)
		c = (char)toupper((unsigned char)c);
	const bool is_port = upper.compare(0, 3, "COM") == 0 || wanted.find('/') != std::string::npos;
	const std::vector<std::string> ports = is_port ? std::vector<std::string>{wanted} : SerialPort::candidates();
	bool busy = false;
	for (auto &p : ports) {
		if (!port_.open(p)) {
			busy = true;
			continue;
		}
		input_.clear();
		holdoff_ = was_on_ = false;
		/* Other devices with a Pico look the same on USB */
		if (identify() && (is_port || wanted.empty() || serial_ == upper)) {
			port_name_ = p;
			if (was_on_ || holdoff_) {
				/* Left on by a program that crashed. After this it wants half a
				 * second of silence, and without settings it stops in any case */
				std::vector<uint8_t> out(256, 0xff);
				append(out, CommonRecord(END_OF_FILE));
				stopped_ = true;
				append_settings(out);
				stopped_ = false;
				if (!send(out, 500)) {
					err = LOST;
					port_.close();
					return false;
				}
				for (int ms = 0; ms < 1300 && poll(); ms += 10)
					std::this_thread::sleep_for(milliseconds(10));
			}
			holdoff_ = stopped_ = false;
			fault_.clear();
			load_calibration(cfg.library_dir);
			return true;
		}
		port_.close();
	}
	if (busy)
		err = "Cannot open the serial port of the Muntjac. Is another program using it?";
	else if (is_port)
		err = "There is no Muntjac on " + wanted + ", or it does not answer.";
	else if (!wanted.empty())
		err = "No Muntjac with serial number " + wanted + " found.";
	else
		err = "No Muntjac found. Check the USB cable, and try it without a USB hub.";
	return false;
}

/* Each Muntjac has a file with values that suppress its carrier, by band and power.
 * They are part of the Portsdown software. */
void MuntjacTx::load_calibration(const std::string &dir)
{
	memset(leak_, -1, sizeof(leak_));
	calibration_ = ", no carrier calibration for this one";
	int label = 0; /* the bands for which there are values */
	const double mhz = cfg_.freq_hz / 1e6;
	if (band_)
		label = 2400;
	else if (mhz >= 430 && mhz <= 450)
		label = 440;
	else if (mhz >= 413.333 && mhz < 430)
		label = 1300; /* for its third harmonic */
	FILE *f = dir.empty() ? nullptr : fopen((dir + "/" + serial_ + ".mjo").c_str(), "r");
	if (!f)
		return;
	calibration_ = label ? ", carrier calibration loaded" : ", no carrier calibration at this frequency";
	char line[200];
	int band, power, i, q;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "%d %d %d %d", &band, &power, &i, &q) == 4 && band == label && power >= 0 && power < 32 &&
		    i >= 0 && i < 64 && q >= 0 && q < 64) {
			leak_[power][0] = (int8_t)i;
			leak_[power][1] = (int8_t)q;
		}
	fclose(f);
}

void MuntjacTx::append_settings(std::vector<uint8_t> &out)
{
	SettingsRecord s;
	s.tx_on[band_] = stopped_ ? 0 : TX_ON;
	s.symbol_rate = cfg_.symbol_rate / 1000;
	s.frequency[band_] = (uint32_t)(cfg_.freq_hz + 0.5);
	s.frame_type = cfg_.short_frames ? 0x10 : 0;
	s.constellation = cfg_.psk8 ? 1 : 0;
	s.fec = (int8_t)cfg_.fec;
	s.pilots = cfg_.pilots ? 1 : 0;
	/* The least power until it says that it transmits, also when it starts again after a gap */
	sent_power_ = transmitting_ ? power_ : 0;
	s.power[band_] = (int8_t)sent_power_;
	/* The files have every fourth power */
	const int8_t *leak = leak_[sent_power_][0] >= 0 ? leak_[sent_power_] : leak_[sent_power_ & ~3];
	if (leak[0] >= 0) {
		s.leak_i[band_] = leak[0];
		s.leak_q[band_] = leak[1];
	}
	s.sequence = ++sequence_;
	append(out, s);
	next_settings_ = Clock::now() + milliseconds(250);
}

/* Without these for a second the Muntjac switches itself off */
bool MuntjacTx::send_settings()
{
	std::vector<uint8_t> out;
	append_settings(out);
	return send(out, 1000);
}

/* The number of each symbol in the standard: the bits it carries */
static uint8_t symbol_number(int i, int q, bool psk8)
{
	if (!psk8)
		return (uint8_t)((i < 0 ? 2 : 0) | (q < 0 ? 1 : 0));
	static const uint8_t by_angle[8] = {1, 0, 4, 6, 2, 3, 7, 5};
	return by_angle[(int)std::lround(std::atan2((double)q, (double)i) * 4 / 3.14159265358979) & 7];
}

bool MuntjacTx::write(const int16_t *iq, size_t count, std::string &err)
{
	if (!port_.is_open() || count != cfg_.buffer_samples) {
		err = "internal buffer error";
		return false;
	}
	symbols_.resize(count);
	for (size_t i = 0; i < count; i++)
		symbols_[i] = symbol_number(iq[2 * i], iq[2 * i + 1], cfg_.psk8);

	/* We keep the pace, because the 2 seconds that fit in its memory at 333 kS/s would
	 * only add delay. It starts when it has 512 ms, which then stay as the reserve.
	 * If its clock is slower than ours the memory fills, and USB makes us wait. */
	auto now = Clock::now();
	if (next_frame_ + std::chrono::seconds(1) < now)
		next_frame_ = now;
	for (;;) {
		if (!poll()) {
			err = LOST;
			return false;
		}
		if (!fault_.empty()) {
			err = fault_;
			return false;
		}
		now = Clock::now();
		const bool power_due = transmitting_ && sent_power_ != power_;
		if (configured_ && (now >= next_settings_ || power_due) && !send_settings()) {
			err = LOST;
			return false;
		}
		if (now >= next_frame_)
			break;
		std::this_thread::sleep_for(std::min<Clock::duration>(milliseconds(2), next_frame_ - now));
	}
	next_frame_ += frame_time_;
	if (holdoff_) { /* this frame is lost, so that the picture stays live */
		if (now - waiting_since_ > std::chrono::seconds(4)) {
			err = LOST;
			return false;
		}
		return true;
	}
	out_.clear();
	if (!configured_) {
		append_settings(out_);
		configured_ = true;
		waiting_since_ = now;
	} else if (!transmitting_ && now - waiting_since_ > std::chrono::seconds(5)) {
		err = "The Muntjac does not start to transmit. Unplug it and plug it in again.";
		return false;
	}
	pack_frame(symbols_.data(), count, cfg_.psk8, out_);
	if (!send(out_, 1000)) {
		err = LOST;
		return false;
	}
	return true;
}

bool MuntjacTx::set_gain(double db)
{
	/* Rounded down: never more than was asked for, within its range. 8PSK needs 2 more
	 * for the same power, says the original */
	power_ = std::max(0, std::min(MAX_POWER, (int)std::floor(MAX_POWER + db + 1e-6))) + (cfg_.psk8 ? 2 : 0);
	return !configured_ || send_settings();
}

bool MuntjacTx::key(double gain_db, std::string &err)
{
	if (!set_gain(gain_db))
		err = LOST;
	return err.empty();
}

void MuntjacTx::close()
{
	if (port_.is_open() && (configured_ || transmitting_)) {
		/* If a frame was cut off, the first bytes complete it */
		std::vector<uint8_t> out(256, 0xff);
		power_ = 0;
		append_settings(out);
		append(out, CommonRecord(END_OF_FILE));
		stopped_ = true;
		append_settings(out);
		stopped_ = false;
		if (send(out, 500)) /* it stops at once and says so 0.1 s later */
			for (int ms = 0; ms < 800 && !stopped_ && poll(); ms += 10)
				std::this_thread::sleep_for(milliseconds(10));
	}
	port_.close();
	configured_ = transmitting_ = stopped_ = false;
}
