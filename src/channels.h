/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <string>
#include <vector>

/* The channels in the settings window, from a text file that the user can edit */
struct Channel {
	double freq; /* MHz, on the air */
	std::string label;
};
struct ChannelList {
	std::string title; /* the name of the list in the window */
	std::vector<Channel> channels;
	std::string problems; /* lines that were left out, or empty */
};
ChannelList parse_channels(const std::string &text);

/* channels.txt in the plugin's configuration folder, or empty */
std::string channels_path();
/* The text of the file. If there is none yet it is made, with the QO-100 channels.
 * Returns false with a reason if the file cannot be read. */
bool read_channels(std::string &text, std::string &err);
bool write_channels(const std::string &text, std::string &err);
/* "2409.25" */
std::string mhz_text(double freq);
