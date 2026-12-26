/*
 * DVB-S (EN 300 421) modulator: TS in, QPSK symbols out.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "dvbs2.h" /* cf, PacketSource, SymbolSource */

namespace dvbs {

using dvbs2::cf;
using dvbs2::PacketSource;

struct Fec {
	const char *name; /* "3/4" */
	int k, n;
	const char *x, *y; /* puncturing: which of the k X and Y bits are sent */
};
/* Code rates ascending */
const std::vector<Fec> &fecs();
/* Null if DVB-S has no such code rate */
const Fec *find_fec(const std::string &name);

/* The only roll-off in the standard. It is not signalled to the receiver. */
static const int ROLLOFF_PCT = 35;

/* Net transport stream rate for a symbol rate */
double ts_bitrate(const Fec &fec, double symbol_rate);

class Modulator : public dvbs2::SymbolSource {
public:
	explicit Modulator(const Fec &fec);
	/* Takes 8 TS packets, one energy dispersal period, and returns their
	 * unit mean power symbols. */
	const std::vector<cf> &next_frame(const PacketSource &source) override;

private:
	void put_byte(uint8_t b);

	Fec fec_;
	uint8_t gf_mul_[16][256]; /* products with the RS generator coefficients */
	std::vector<uint8_t> prbs_;
	std::vector<uint8_t> fifo_[12]; /* interleaver branches */
	size_t fifo_pos_[12] = {};
	unsigned shift_ = 0; /* convolutional encoder, newest bit in bit 6 */
	int phase_ = 0;      /* position in the puncturing pattern */
	int pending_ = -1;   /* first bit of a symbol that is not complete yet */
	std::vector<cf> out_;
};

} // namespace dvbs
