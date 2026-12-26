/*
 * DVB-S (EN 300 421) modulator.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dvbs.h"

#include <cmath>
#include <cstring>
#include <utility>

namespace dvbs {

const std::vector<Fec> &fecs()
{
	static const std::vector<Fec> list = {
		{"1/2", 1, 2, "1", "1"},
		{"2/3", 2, 3, "10", "11"},
		{"3/4", 3, 4, "101", "110"},
		{"5/6", 5, 6, "10101", "11010"},
		{"7/8", 7, 8, "1000101", "1111010"},
	};
	return list;
}

const Fec *find_fec(const std::string &name)
{
	for (auto &f : fecs())
		if (name == f.name)
			return &f;
	return nullptr;
}

double ts_bitrate(const Fec &fec, double symbol_rate)
{
	return symbol_rate * 2 * fec.k / fec.n * 188 / 204;
}

static uint8_t gf_mul(uint8_t a, uint8_t b) /* x^8 + x^4 + x^3 + x^2 + 1 */
{
	uint8_t r = 0;
	for (; b; b >>= 1) {
		if (b & 1)
			r ^= a;
		a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1D : 0));
	}
	return r;
}

Modulator::Modulator(const Fec &fec) : fec_(fec)
{
	/* RS(204,188) generator, roots 2^0 to 2^15. g[0] is the x^15 term. */
	uint8_t g[17] = {1}, root = 1;
	for (int i = 0; i < 16; i++) {
		for (int j = i + 1; j > 0; j--)
			g[j] ^= gf_mul(g[j - 1], root);
		root = gf_mul(root, 2);
	}
	for (int j = 0; j < 16; j++)
		for (int v = 0; v < 256; v++)
			gf_mul_[j][v] = gf_mul(g[j + 1], (uint8_t)v);

	/* Energy dispersal, 1 + x^14 + x^15, for the bytes after the first sync */
	uint32_t sr = 0x4A80; /* 100101010000000 */
	prbs_.resize(8 * 188 - 1);
	for (auto &b : prbs_) {
		b = 0;
		for (int i = 0; i < 8; i++) {
			const uint32_t f = (sr ^ (sr >> 1)) & 1;
			b = (uint8_t)((b << 1) | f);
			sr = (sr >> 1) | (f << 14);
		}
	}

	for (int j = 0; j < 12; j++)
		fifo_[j].assign(17 * j, 0);
	out_.reserve(8 * 204 * 8);
}

void Modulator::put_byte(uint8_t byte)
{
	static const float a = (float)std::sqrt(0.5);
	auto parity = [](unsigned v) {
		v ^= v >> 4;
		return (int)((0x6996u >> (v & 15)) & 1);
	};
	auto put = [this](int bit) {
		if (pending_ < 0) {
			pending_ = bit;
		} else {
			out_.push_back(cf(pending_ ? -a : a, bit ? -a : a));
			pending_ = -1;
		}
	};
	for (int i = 7; i >= 0; i--) {
		shift_ = (shift_ >> 1) | (((byte >> i) & 1u) << 6);
		/* Sent in the order X, Y; pairs of what is left become I, Q */
		if (fec_.x[phase_] == '1')
			put(parity(shift_ & 0171));
		if (fec_.y[phase_] == '1')
			put(parity(shift_ & 0133));
		if (++phase_ == fec_.k)
			phase_ = 0;
	}
}

const std::vector<cf> &Modulator::next_frame(const PacketSource &source)
{
	out_.clear();
	for (int p = 0; p < 8; p++) {
		uint8_t b[204];
		source(b);
		for (int i = 1; i < 188; i++)
			b[i] ^= prbs_[p * 188 + i - 1];
		b[0] = p ? 0x47 : 0xB8; /* inverted sync starts the period */

		uint8_t *par = b + 188;
		memset(par, 0, 16);
		for (int i = 0; i < 188; i++) {
			const uint8_t fb = b[i] ^ par[0];
			for (int j = 0; j < 15; j++)
				par[j] = par[j + 1] ^ gf_mul_[j][fb];
			par[15] = gf_mul_[15][fb];
		}

		/* 204 = 17 * 12, so the sync byte always takes branch 0 */
		for (int i = 0; i < 204; i++) {
			const int j = i % 12;
			uint8_t v = b[i];
			if (j) {
				std::swap(v, fifo_[j][fifo_pos_[j]]);
				if (++fifo_pos_[j] == fifo_[j].size())
					fifo_pos_[j] = 0;
			}
			put_byte(v);
		}
	}
	return out_;
}

} // namespace dvbs
