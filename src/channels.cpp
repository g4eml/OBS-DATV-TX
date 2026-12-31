/*
 * The channel list: a text file, one channel in each line.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "channels.h"
#include "output.h"
#include <algorithm>
#include <cstdio>
#include <util/platform.h>

/* QO-100 wideband transponder band plan, narrow DATV channels */
static const char default_text[] = R"(# Channel list of DATV Tx.
# Each line is a channel: the on-air frequency in MHz, a space, and any name.
# Write the frequency with a point: 1249.25
# "Title:" is the name of the list in the window. Lines with # are ignored.
# "Other frequency" is always added at the end.

Title: QO-100 Channel

2403.25 QO-100  1: up 2403.25, down 10492.75
2403.75 QO-100  2: up 2403.75, down 10493.25
2404.25 QO-100  3: up 2404.25, down 10493.75
2404.75 QO-100  4: up 2404.75, down 10494.25
2405.25 QO-100  5: up 2405.25, down 10494.75
2405.75 QO-100  6: up 2405.75, down 10495.25
2406.25 QO-100  7: up 2406.25, down 10495.75
2406.75 QO-100  8: up 2406.75, down 10496.25
2407.25 QO-100  9: up 2407.25, down 10496.75
2407.75 QO-100 10: up 2407.75, down 10497.25
2408.25 QO-100 11: up 2408.25, down 10497.75
2408.75 QO-100 12: up 2408.75, down 10498.25
2409.25 QO-100 13: up 2409.25, down 10498.75
2409.75 QO-100 14: up 2409.75, down 10499.25
)";

static std::string trim(const std::string &s)
{
	const char *blank = " \t\r";
	const size_t a = s.find_first_not_of(blank);
	return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(blank) - a + 1);
}

std::string mhz_text(double freq)
{
	char b[40];
	snprintf(b, sizeof(b), "%.12g", freq);
	return b;
}

/* "Title: name" or "Title = name", in capitals or not */
static bool is_title(const std::string &line, std::string &title)
{
	static const char word[] = "title";
	for (size_t i = 0; i < 5; i++)
		if (i >= line.size() || (line[i] | 0x20) != word[i])
			return false;
	const std::string rest = trim(line.substr(5));
	if (rest.empty() || (rest[0] != ':' && rest[0] != '='))
		return false;
	title = trim(rest.substr(1));
	return true;
}

ChannelList parse_channels(const std::string &text)
{
	ChannelList l;
	int number = 0;
	for (size_t at = 0; at < text.size();) {
		const size_t end = std::min(text.find('\n', at), text.size());
		const std::string line = trim(text.substr(at, end - at));
		at = end + 1;
		number++;
		if (line.empty() || line[0] == '#' || is_title(line, l.title))
			continue;

		const std::string freq = line.substr(0, line.find_first_of(" \t"));
		std::string name = trim(line.substr(freq.size())), why;
		/* Strict, because a wrong guess would transmit somewhere else: "1,249" could
		 * mean two things. os_strtod() does not depend on the language of the system. */
		double f = 0;
		if (freq.find(',') != std::string::npos)
			why = "write the frequency with a point, not a comma";
		else if (freq.find_first_not_of("0123456789.") != std::string::npos || freq.find('.') != freq.rfind('.'))
			why = "it must start with a frequency in MHz, then a space";
		else if (f = os_strtod(freq.c_str()); !(f >= 1 && f <= 50000))
			why = "the frequency must be 1 to 50000 MHz";
		for (auto &c : l.channels)
			if (why.empty() && c.freq == f) /* the window tells them apart by frequency */
				why = "this frequency is in the list already";
		if (why.empty())
			l.channels.push_back({f, name.empty() ? mhz_text(f) + " MHz" : name});
		else
			l.problems += (l.problems.empty() ? "Line " : "\nLine ") + std::to_string(number) + ": " + why + ".";
	}
	if (l.title.empty())
		l.title = "Channel";
	return l;
}

std::string channels_path()
{
	char *p = obs_module_config_path("channels.txt");
	const std::string path = p ? p : "";
	bfree(p);
	return path;
}

bool write_channels(const std::string &text, std::string &err)
{
	const std::string path = channels_path();
	char *dir = obs_module_config_path("");
	if (dir)
		os_mkdirs(dir);
	bfree(dir);
	if (!path.empty() && os_quick_write_utf8_file_safe(path.c_str(), text.c_str(), text.size(), false, "tmp", "bak"))
		return true;
	err = "Cannot write " + path;
	plog(LOG_WARNING, "%s", err.c_str());
	return false;
}

bool read_channels(std::string &text, std::string &err)
{
	const std::string path = channels_path();
	text = default_text;
	if (path.empty() || !os_file_exists(path.c_str())) {
		std::string ignored; /* without a file the list still works */
		write_channels(text, ignored);
		return true;
	}
	if (char *s = os_quick_read_utf8_file(path.c_str())) {
		text = s;
		bfree(s);
		return true;
	}
	text.clear();
	if (const int64_t size = os_get_file_size(path.c_str()); size >= 0 && size <= 3)
		return true; /* empty, or only a byte order mark */
	err = "Cannot read " + path;
	return false;
}
