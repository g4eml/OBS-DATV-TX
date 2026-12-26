/*
 * DVB-S2 (EN 302 307-1) CCM broadcast modulator.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dvbs2.h"
#include "ldpc_tables.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace dvbs2 {

static const double PI = 3.14159265358979323846;

const std::vector<ModCod> &modcods()
{
	using C = Constellation;
	static const std::vector<ModCod> list = {
		{1, "QPSK 1/4", C::QPSK, 0, 0, 0},
		{2, "QPSK 1/3", C::QPSK, 1, 0, 0},
		{3, "QPSK 2/5", C::QPSK, 2, 0, 0},
		{4, "QPSK 1/2", C::QPSK, 3, 0, 0},
		{5, "QPSK 3/5", C::QPSK, 4, 0, 0},
		{6, "QPSK 2/3", C::QPSK, 5, 0, 0},
		{7, "QPSK 3/4", C::QPSK, 6, 0, 0},
		{8, "QPSK 4/5", C::QPSK, 7, 0, 0},
		{9, "QPSK 5/6", C::QPSK, 8, 0, 0},
		{10, "QPSK 8/9", C::QPSK, 9, 0, 0},
		{11, "QPSK 9/10", C::QPSK, 10, 0, 0},
		{12, "8PSK 3/5", C::PSK8, 4, 0, 0},
		{13, "8PSK 2/3", C::PSK8, 5, 0, 0},
		{14, "8PSK 3/4", C::PSK8, 6, 0, 0},
		{15, "8PSK 5/6", C::PSK8, 8, 0, 0},
		{16, "8PSK 8/9", C::PSK8, 9, 0, 0},
		{17, "8PSK 9/10", C::PSK8, 10, 0, 0},
		{18, "16APSK 2/3", C::APSK16, 5, 3.15f, 0},
		{19, "16APSK 3/4", C::APSK16, 6, 2.85f, 0},
		{20, "16APSK 4/5", C::APSK16, 7, 2.75f, 0},
		{21, "16APSK 5/6", C::APSK16, 8, 2.70f, 0},
		{22, "16APSK 8/9", C::APSK16, 9, 2.60f, 0},
		{23, "16APSK 9/10", C::APSK16, 10, 2.57f, 0},
		{24, "32APSK 3/4", C::APSK32, 6, 2.84f, 5.27f},
		{25, "32APSK 4/5", C::APSK32, 7, 2.72f, 4.87f},
		{26, "32APSK 5/6", C::APSK32, 8, 2.64f, 4.64f},
		{27, "32APSK 8/9", C::APSK32, 9, 2.54f, 4.33f},
		{28, "32APSK 9/10", C::APSK32, 10, 2.53f, 4.30f},
	};
	return list;
}

const ModCod *find_modcod(int modcod)
{
	for (auto &m : modcods())
		if (m.modcod == modcod)
			return &m;
	return nullptr;
}

/* ---- FEC parameters --------------------------------------------------- */

struct Ldpc {
	int n, k;
	const int *deg, *len, *pos;
};

template<class T> static Ldpc ldpc_of()
{
	return {T::N, T::K, T::DEG, T::LEN, T::POS};
}

static bool get_ldpc(bool short_frames, int rate, Ldpc &out)
{
	if (!short_frames) {
		switch (rate) {
		case 0: out = ldpc_of<DVB_S2_TABLE_B1>(); return true;
		case 1: out = ldpc_of<DVB_S2_TABLE_B2>(); return true;
		case 2: out = ldpc_of<DVB_S2_TABLE_B3>(); return true;
		case 3: out = ldpc_of<DVB_S2_TABLE_B4>(); return true;
		case 4: out = ldpc_of<DVB_S2_TABLE_B5>(); return true;
		case 5: out = ldpc_of<DVB_S2_TABLE_B6>(); return true;
		case 6: out = ldpc_of<DVB_S2_TABLE_B7>(); return true;
		case 7: out = ldpc_of<DVB_S2_TABLE_B8>(); return true;
		case 8: out = ldpc_of<DVB_S2_TABLE_B9>(); return true;
		case 9: out = ldpc_of<DVB_S2_TABLE_B10>(); return true;
		case 10: out = ldpc_of<DVB_S2_TABLE_B11>(); return true;
		}
	} else {
		switch (rate) {
		case 0: out = ldpc_of<DVB_S2_TABLE_C1>(); return true;
		case 1: out = ldpc_of<DVB_S2_TABLE_C2>(); return true;
		case 2: out = ldpc_of<DVB_S2_TABLE_C3>(); return true;
		case 3: out = ldpc_of<DVB_S2_TABLE_C4>(); return true;
		case 4: out = ldpc_of<DVB_S2_TABLE_C5>(); return true;
		case 5: out = ldpc_of<DVB_S2_TABLE_C6>(); return true;
		case 6: out = ldpc_of<DVB_S2_TABLE_C7>(); return true;
		case 7: out = ldpc_of<DVB_S2_TABLE_C8>(); return true;
		case 8: out = ldpc_of<DVB_S2_TABLE_C9>(); return true;
		case 9: out = ldpc_of<DVB_S2_TABLE_C10>(); return true;
		}
	}
	return false;
}

static int bch_t(bool short_frames, int rate)
{
	if (short_frames)
		return 12;
	if (rate == 5 || rate == 8)
		return 10; /* 2/3, 5/6 */
	if (rate >= 9)
		return 8; /* 8/9, 9/10 */
	return 12;
}

static int bch_parity(bool short_frames, int rate)
{
	return bch_t(short_frames, rate) * (short_frames ? 14 : 16);
}

/* ---- Config ----------------------------------------------------------- */

bool Config::valid() const
{
	const ModCod *m = find_modcod(modcod);
	Ldpc l;
	return m && get_ldpc(short_frames, m->rate, l) &&
	       (rolloff_pct == 35 || rolloff_pct == 25 || rolloff_pct == 20);
}

int Config::payload_bytes() const
{
	const ModCod *m = find_modcod(modcod);
	Ldpc l;
	if (!m || !get_ldpc(short_frames, m->rate, l))
		return 0;
	return (l.k - bch_parity(short_frames, m->rate) - 80) / 8;
}

int Config::plframe_symbols() const
{
	const ModCod *m = find_modcod(modcod);
	int data = (short_frames ? 16200 : 64800) / (int)m->constellation;
	int slots = data / 90;
	return 90 + data + (pilots ? ((slots - 1) / 16) * 36 : 0);
}

double Config::ts_bitrate(double symbol_rate) const
{
	if (!valid())
		return 0;
	return symbol_rate * payload_bytes() * 8.0 / plframe_symbols();
}

/* ---- helpers ---------------------------------------------------------- */

static uint8_t crc8(const uint8_t *p, int len)
{
	static uint8_t table[256];
	static const bool init = [] {
		for (int i = 0; i < 256; i++) {
			uint8_t c = (uint8_t)i;
			for (int b = 0; b < 8; b++)
				c = (uint8_t)((c << 1) ^ ((c & 0x80) ? 0xD5 : 0));
			table[i] = c;
		}
		return true;
	}();
	(void)init;
	uint8_t crc = 0;
	while (len--)
		crc = table[crc ^ *p++];
	return crc;
}

static std::vector<cf> make_points(const ModCod &m)
{
	auto pol = [](double r, double turns) {
		return cf((float)(r * std::cos(2 * PI * turns)), (float)(r * std::sin(2 * PI * turns)));
	};
	std::vector<cf> p;
	switch (m.constellation) {
	case Constellation::QPSK:
		for (double a : {0.5, 3.5, 1.5, 2.5})
			p.push_back(pol(1, a / 4));
		break;
	case Constellation::PSK8:
		for (double a : {1, 0, 4, 5, 2, 7, 3, 6})
			p.push_back(pol(1, a / 8));
		break;
	case Constellation::APSK16: {
		double r1 = std::sqrt(4 / (1 + 3.0 * m.gamma1 * m.gamma1)), r2 = m.gamma1 * r1;
		for (double a : {1.5, 10.5, 4.5, 7.5, 0.5, 11.5, 5.5, 6.5, 2.5, 9.5, 3.5, 8.5})
			p.push_back(pol(r2, a / 12));
		for (double a : {0.5, 3.5, 1.5, 2.5})
			p.push_back(pol(r1, a / 4));
		break;
	}
	case Constellation::APSK32: {
		double r1 = std::sqrt(8 / (1 + 3.0 * m.gamma1 * m.gamma1 + 4.0 * m.gamma2 * m.gamma2));
		double r2 = m.gamma1 * r1, r3 = m.gamma2 * r1;
		for (double a : {1.5, 2.5, 10.5, 9.5, 4.5, 3.5, 7.5, 8.5})
			p.push_back(pol(r2, a / 12));
		for (double a : {1, 3, 14, 12, 6, 4, 9, 11})
			p.push_back(pol(r3, a / 16));
		const double mid[4] = {0.5, 11.5, 5.5, 6.5}, in[4] = {0.5, 3.5, 1.5, 2.5};
		for (int i = 0; i < 4; i++) {
			p.push_back(pol(r2, mid[i] / 12));
			p.push_back(pol(r1, in[i] / 4));
		}
		for (double a : {0, 2, 15, 13, 7, 5, 8, 10})
			p.push_back(pol(r3, a / 16));
		break;
	}
	}
	return p;
}

/* ---- Modulator -------------------------------------------------------- */

Modulator::Modulator(const Config &cfg) : cfg_(cfg), mc_(find_modcod(cfg.modcod))
{
	Ldpc l;
	if (!cfg.valid() || !get_ldpc(cfg.short_frames, mc_->rate, l))
		throw std::invalid_argument("unsupported DVB-S2 mode");

	nldpc_ = l.n;
	kldpc_ = l.k;
	bch_parity_ = bch_parity(cfg.short_frames, mc_->rate);
	kbch_ = kldpc_ - bch_parity_;
	bits_.resize(nldpc_);
	points_ = make_points(*mc_);

	/* Flatten the LDPC table */
	const int *pos = l.pos;
	for (int s = 0; l.deg[s]; s++) {
		for (int g = 0; g < l.len[s]; g++) {
			ldpc_deg_.push_back((uint8_t)l.deg[s]);
			for (int d = 0; d < l.deg[s]; d++)
				ldpc_addr_.push_back((uint32_t)*pos++);
		}
	}

	/* BCH generator: product of the first t minimal polynomials,
	 * EN 302 307-1 tables 6a / 6b */
	static const uint32_t poly_n[12] = {0x1002d, 0x10173, 0x10fbd, 0x15a55, 0x11f2f, 0x1f7b5,
					    0x1af65, 0x17367, 0x10ea1, 0x175a7, 0x13a2d, 0x11ae3};
	static const uint32_t poly_s[12] = {0x402b, 0x4941, 0x4647, 0x5591, 0x6b55, 0x6389,
					    0x6ce5, 0x4f21, 0x460f, 0x5a49, 0x5811, 0x65ef};
	std::vector<uint8_t> g = {1};
	for (int i = 0; i < bch_t(cfg.short_frames, mc_->rate); i++) {
		uint32_t p = cfg.short_frames ? poly_s[i] : poly_n[i];
		int deg = cfg.short_frames ? 14 : 16;
		std::vector<uint8_t> r(g.size() + deg, 0);
		for (size_t a = 0; a < g.size(); a++)
			if (g[a])
				for (int b = 0; b <= deg; b++)
					r[a + b] ^= (p >> b) & 1;
		g = r;
	}
	for (int i = 0; i < bch_parity_; i++) /* leading term implied */
		if (g[i])
			gen_[i / 64] |= 1ULL << (i % 64);

	/* Baseband scrambler, 1 + x^14 + x^15 */
	uint32_t sr = 0x4A80; /* 100101010000000 */
	bb_prbs_.resize(kbch_);
	for (auto &b : bb_prbs_) {
		uint32_t f = (sr ^ (sr >> 1)) & 1;
		b = (uint8_t)f;
		sr = (sr >> 1) | (f << 14);
	}

	/* Physical layer scrambler, gold code 0 */
	uint32_t x = 1, y = 0x3FFFF;
	auto par = [](uint32_t v) {
		v ^= v >> 16;
		v ^= v >> 8;
		v ^= v >> 4;
		return (0x6996u >> (v & 15)) & 1;
	};
	pl_scramble_.resize(cfg.plframe_symbols() - 90);
	for (auto &r : pl_scramble_) {
		uint32_t lo = (x ^ y) & 1;
		uint32_t hi = par(x & 0x8050) ^ par(y & 0xFF60);
		r = (uint8_t)(2 * hi + lo);
		x = (x >> 1) | (par(x & 0x0081) << 17);
		y = (y >> 1) | (par(y & 0x04A1) << 17);
	}

	/* PL header: SOF + PLS code, pi/2 BPSK */
	static const uint32_t G[6] = {0x55555555, 0x33333333, 0x0f0f0f0f, 0x00ff00ff, 0x0000ffff, 0xffffffff};
	const uint32_t SOF = 0x18D2E82;
	const uint64_t PLSCR = 0x719D83C953422DFAULL;
	uint32_t pls6 = ((uint32_t)cfg.modcod << 1) | (cfg.short_frames ? 1 : 0), y32 = 0;
	for (int i = 0; i < 6; i++)
		if (pls6 & (0x20u >> i))
			y32 ^= G[i];
	std::vector<uint8_t> hb;
	for (int i = 25; i >= 0; i--)
		hb.push_back((SOF >> i) & 1);
	for (int i = 0; i < 64; i++) {
		uint32_t b = (y32 >> (31 - i / 2)) & 1;
		if (i & 1)
			b ^= cfg.pilots ? 1 : 0;
		b ^= (uint32_t)(PLSCR >> (63 - i)) & 1;
		hb.push_back((uint8_t)b);
	}
	const float a = (float)std::sqrt(0.5);
	for (int i = 0; i < 90; i++) {
		float v = hb[i] ? -a : a;
		header_.push_back((i & 1) ? cf(-v, v) : cf(v, v));
	}
	out_.reserve(cfg.plframe_symbols());
}

uint8_t Modulator::next_ts_byte(const PacketSource &source)
{
	if (packet_pos_ == 188) {
		source(packet_);
		/* The sync byte is replaced by the CRC-8 of the previous packet */
		packet_[0] = prev_crc_;
		prev_crc_ = crc8(packet_ + 1, 187);
		packet_pos_ = 0;
	}
	return packet_[packet_pos_++];
}

void Modulator::bch_encode()
{
	uint64_t r[3] = {};
	const int top_w = (bch_parity_ - 1) / 64, top_b = (bch_parity_ - 1) % 64;
	for (int i = 0; i < kbch_; i++) {
		uint64_t fb = ((r[top_w] >> top_b) & 1) ^ bits_[i];
		r[2] = (r[2] << 1) | (r[1] >> 63);
		r[1] = (r[1] << 1) | (r[0] >> 63);
		r[0] <<= 1;
		uint64_t m = 0 - fb;
		r[0] ^= gen_[0] & m;
		r[1] ^= gen_[1] & m;
		r[2] ^= gen_[2] & m;
	}
	for (int i = 0; i < bch_parity_; i++) {
		int b = bch_parity_ - 1 - i;
		bits_[kbch_ + i] = (r[b / 64] >> (b % 64)) & 1;
	}
}

void Modulator::ldpc_encode()
{
	const int np = nldpc_ - kldpc_, q = np / 360;
	uint8_t *par = &bits_[kldpc_];
	memset(par, 0, np);
	const uint32_t *addr = ldpc_addr_.data();
	const uint8_t *in = bits_.data();
	for (uint8_t deg : ldpc_deg_) {
		for (int d = 0; d < deg; d++) {
			uint32_t a = addr[d];
			for (int j = 0; j < 360; j++) {
				par[a] ^= in[j];
				a += q;
				if (a >= (uint32_t)np)
					a -= np;
			}
		}
		addr += deg;
		in += 360;
	}
	for (int i = 1; i < np; i++)
		par[i] ^= par[i - 1];
}

const std::vector<cf> &Modulator::next_frame(const PacketSource &source)
{
	/* BBHEADER */
	const int dfl = kbch_ - 80;
	const int ro = cfg_.rolloff_pct == 35 ? 0 : cfg_.rolloff_pct == 25 ? 1 : 2;
	const int syncd = (packet_pos_ % 188) ? (188 - packet_pos_) * 8 : 0;
	uint8_t h[10] = {(uint8_t)(0xF0 | ro), 0, 1504 >> 8, 1504 & 255, (uint8_t)(dfl >> 8), (uint8_t)dfl, 0x47,
			 (uint8_t)(syncd >> 8), (uint8_t)syncd, 0};
	h[9] = crc8(h, 9);

	for (int i = 0; i < kbch_ / 8; i++) {
		uint8_t v = i < 10 ? h[i] : next_ts_byte(source);
		for (int b = 0; b < 8; b++)
			bits_[i * 8 + b] = ((v >> (7 - b)) & 1) ^ bb_prbs_[i * 8 + b];
	}
	bch_encode();
	ldpc_encode();

	/* Bit interleaving, mapping, pilots, PL scrambling */
	const int m = (int)mc_->constellation, rows = nldpc_ / m;
	const cf pilot((float)std::sqrt(0.5), (float)std::sqrt(0.5));
	out_.assign(header_.begin(), header_.end());
	const uint8_t *rot = pl_scramble_.data();
	auto put = [&](cf s) {
		switch (*rot++) {
		case 0: out_.push_back(s); break;
		case 1: out_.push_back(cf(-s.imag(), s.real())); break;
		case 2: out_.push_back(-s); break;
		default: out_.push_back(cf(s.imag(), -s.real())); break;
		}
	};
	const bool reversed = mc_->constellation == Constellation::PSK8 && mc_->rate == 4; /* 8PSK 3/5 */
	for (int i = 0; i < rows; i++) {
		if (cfg_.pilots && i && i % 1440 == 0)
			for (int k = 0; k < 36; k++)
				put(pilot);
		unsigned v = 0;
		if (m == 2)
			v = (bits_[2 * i] << 1) | bits_[2 * i + 1];
		else
			for (int c = 0; c < m; c++)
				v = (v << 1) | bits_[(reversed ? m - 1 - c : c) * rows + i];
		put(points_[v]);
	}
	return out_;
}

/* ---- Interpolator ----------------------------------------------------- */

Interpolator::Interpolator(int osr, float rolloff, int span) : osr_(osr), span_(span)
{
	const int n = osr * span;
	std::vector<double> h(n);
	const double b = rolloff, mid = (n - 1) / 2.0;
	double energy = 0;
	for (int i = 0; i < n; i++) {
		double t = (i - mid) / osr, v;
		if (std::fabs(t) < 1e-9)
			v = 1 - b + 4 * b / PI;
		else if (std::fabs(std::fabs(4 * b * t) - 1) < 1e-9)
			v = b / std::sqrt(2.0) *
			    ((1 + 2 / PI) * std::sin(PI / (4 * b)) + (1 - 2 / PI) * std::cos(PI / (4 * b)));
		else
			v = (std::sin(PI * t * (1 - b)) + 4 * b * t * std::cos(PI * t * (1 + b))) /
			    (PI * t * (1 - 16 * b * b * t * t));
		/* Taper only the outer part, keeping the pulse close to ideal */
		double u = std::fabs(i - mid) / (n / 2.0);
		if (u > 0.5)
			v *= 0.5 * (1 + std::cos(PI * (u - 0.5) / 0.5));
		h[i] = v;
		energy += v * v;
	}
	/* Unit mean symbol power -> unit mean sample power */
	const double g = std::sqrt(osr / energy);
	taps_.resize(n);
	for (int p = 0; p < osr; p++)
		for (int k = 0; k < span; k++)
			taps_[p * span + k] = (float)(g * h[(span - 1 - k) * osr + p]);
	hist_i_.assign(span - 1, 0.f);
	hist_q_.assign(span - 1, 0.f);
}

void Interpolator::process(const cf *sym, size_t n, float rms, std::vector<int16_t> &iq)
{
	const size_t keep = span_ - 1;
	hist_i_.resize(keep + n);
	hist_q_.resize(keep + n);
	for (size_t i = 0; i < n; i++) {
		hist_i_[keep + i] = sym[i].real();
		hist_q_[keep + i] = sym[i].imag();
	}
	size_t o = iq.size();
	iq.resize(o + n * osr_ * 2);
	const float scale = rms * 32767.f;
	auto sat = [this](float v) -> int16_t {
		if (v > 32767.f || v < -32767.f) {
			clipped_++;
			return v > 0 ? 32767 : -32767;
		}
		return (int16_t)std::lrintf(v);
	};
	for (size_t s = 0; s < n; s++) {
		const float *hi = &hist_i_[s], *hq = &hist_q_[s];
		for (int p = 0; p < osr_; p++) {
			const float *t = &taps_[p * span_];
			/* Four accumulators so compilers can vectorise */
			float ai[4] = {}, aq[4] = {};
			for (int k = 0; k + 3 < span_; k += 4)
				for (int j = 0; j < 4; j++) {
					ai[j] += hi[k + j] * t[k + j];
					aq[j] += hq[k + j] * t[k + j];
				}
			iq[o++] = sat((ai[0] + ai[1] + ai[2] + ai[3]) * scale);
			iq[o++] = sat((aq[0] + aq[1] + aq[2] + aq[3]) * scale);
		}
	}
	std::copy(hist_i_.end() - keep, hist_i_.end(), hist_i_.begin());
	std::copy(hist_q_.end() - keep, hist_q_.end(), hist_q_.begin());
	hist_i_.resize(keep);
	hist_q_.resize(keep);
}

} // namespace dvbs2
