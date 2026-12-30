/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "radio.h"
#include "hackrf.h"
#include "lime.h"
#include "muntjac.h"
#include "pluto.h"

static const RadioInfo radios[] = {
	{"pluto", "Pluto", 70, 6000, -89, 0.5, true},
	{"udp", "Pluto", 70, 6000, -89, 0.5, false}, /* F5OEO firmware, see f5oeo.cpp */
	{"hackrf", "HackRF", 1, 6000, -47, 1, true},
	{"lime", "LimeSDR Mini", 30, 3500, -52, 1, true},
	/* The ranges in the data sheet of its AT86RF215 */
	{"muntjac", "Muntjac", 389.5, 2483.5, -muntjac::MAX_POWER, 1, true, {{510, 779}, {1020, 2400}}},
};

bool RadioInfo::covers(double mhz) const
{
	for (auto &g : gaps)
		if (mhz > g.from && mhz < g.to)
			return false;
	return mhz >= min_mhz && mhz <= max_mhz;
}

const RadioInfo *radio_info(const std::string &mode)
{
	for (auto &r : radios)
		if (mode == r.mode)
			return &r;
	return nullptr;
}

std::unique_ptr<RadioTx> create_radio(const std::string &mode)
{
	if (mode == "pluto")
		return std::unique_ptr<RadioTx>(new PlutoTx);
	if (mode == "hackrf")
		return std::unique_ptr<RadioTx>(new HackrfTx);
	if (mode == "lime")
		return std::unique_ptr<RadioTx>(new LimeTx);
	if (mode == "muntjac")
		return std::unique_ptr<RadioTx>(new MuntjacTx);
	return nullptr;
}
