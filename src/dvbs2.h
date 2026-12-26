/*
 * DVB-S2 (EN 302 307-1) CCM broadcast modulator: TS in, symbols / IQ out.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <complex>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace dvbs2 {

enum class Constellation { QPSK = 2, PSK8 = 3 }; /* bits per symbol */

struct ModCod {
	int modcod;             /* 1..17, as signalled in the PL header */
	const char *modulation; /* "QPSK" */
	const char *fec;        /* "2/3" */
	Constellation constellation;
	int rate; /* index: 0=1/4 1=1/3 2=2/5 3=1/2 4=3/5 5=2/3 6=3/4 7=4/5 8=5/6 9=8/9 10=9/10 */
};

/* QPSK and 8PSK, code rates ascending. The standard's 16APSK and 32APSK modes
 * are left out on purpose: they are not practical for amateur television. */
const std::vector<ModCod> &modcods();
/* These return null if there is no such mode */
const ModCod *find_modcod(int modcod);
const ModCod *find_modcod(const std::string &modulation, const std::string &fec);

struct Config {
	int modcod = 6; /* QPSK 2/3 */
	bool short_frames = false;
	bool pilots = false;
	int rolloff_pct = 20; /* 35, 25 or 20 */

	/* False for combinations the standard does not define (9/10 short). */
	bool valid() const;
	int payload_bytes() const; /* TS bytes carried per PLFRAME */
	int plframe_symbols() const;
	/* Net transport stream rate for a symbol rate */
	double ts_bitrate(double symbol_rate) const;
};

using cf = std::complex<float>;
using PacketSource = std::function<void(uint8_t *packet188)>;

/* What the transmit loop needs from a modulator, DVB-S or DVB-S2 */
class SymbolSource {
public:
	virtual ~SymbolSource() = default;
	virtual const std::vector<cf> &next_frame(const PacketSource &source) = 0;
};

class Modulator : public SymbolSource {
public:
	explicit Modulator(const Config &cfg);
	/* Pulls TS packets as needed and produces exactly one PLFRAME of
	 * unit mean power symbols. */
	const std::vector<cf> &next_frame(const PacketSource &source) override;

private:
	uint8_t next_ts_byte(const PacketSource &source);
	void bch_encode();
	void ldpc_encode();

	Config cfg_;
	const ModCod *mc_;
	int kbch_, kldpc_, nldpc_, bch_parity_;
	std::vector<uint8_t> bits_;       /* one bit per byte, nldpc long */
	std::vector<uint8_t> bb_prbs_;    /* baseband scrambler */
	std::vector<uint8_t> pl_scramble_; /* 0..3: rotation in quarter turns */
	std::vector<cf> points_;
	std::vector<cf> header_;
	std::vector<cf> out_;
	uint64_t gen_[3] = {};
	std::vector<uint32_t> ldpc_addr_;
	std::vector<uint8_t> ldpc_deg_; /* per group of 360 info bits */
	uint8_t packet_[188];
	int packet_pos_ = 188;
	uint8_t prev_crc_ = 0;
};

/* Root raised cosine pulse shaping with integer interpolation. */
class Interpolator {
public:
	Interpolator(int osr, float rolloff, int span_symbols = 48);
	/* Appends n*osr interleaved I,Q int16 samples. rms is relative to
	 * full scale. */
	void process(const cf *sym, size_t n, float rms, std::vector<int16_t> &iq);
	uint64_t clipped() const { return clipped_; }

private:
	int osr_, span_;
	std::vector<float> taps_; /* osr_ phases of span_ taps */
	std::vector<float> hist_i_, hist_q_;
	uint64_t clipped_ = 0;
};

} // namespace dvbs2
