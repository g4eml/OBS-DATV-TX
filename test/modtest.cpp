/* Modulator test tool: TS file in, int16 IQ out.
 * modtest in.ts out.iq modcod short pilots rolloff osr [snr_dB]
 * With an FEC such as 3/4 in place of modcod: DVB-S (short, pilots, rolloff ignored) */
#include "../src/dvbs.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
int main(int c, char **v)
{
	if (c < 8)
		return 1;
	dvbs2::Config cfg;
	cfg.modcod = atoi(v[3]);
	cfg.short_frames = atoi(v[4]);
	cfg.pilots = atoi(v[5]);
	cfg.rolloff_pct = atoi(v[6]);
	int osr = atoi(v[7]);
	double snr = c > 8 ? atof(v[8]) : 100;
	const dvbs::Fec *fec = dvbs::find_fec(v[3]);
	if (fec)
		cfg.rolloff_pct = dvbs::ROLLOFF_PCT;
	else if (!cfg.valid())
		return 2;
	FILE *in = fopen(v[1], "rb"), *out = fopen(v[2], "wb");
	std::unique_ptr<dvbs2::SymbolSource> mod;
	if (fec)
		mod.reset(new dvbs::Modulator(*fec));
	else
		mod.reset(new dvbs2::Modulator(cfg));
	dvbs2::Interpolator ip(osr, cfg.rolloff_pct / 100.f);
	bool eof = false;
	double pk = 0, pw = 0;
	size_t ns = 0;
	std::mt19937 rng(1);
	std::normal_distribution<float> nd;
	int extra = fec ? 20 : 6; /* flush the receiver */
	while (!eof || extra-- > 0) {
		auto &s = mod->next_frame([&](uint8_t *p) {
			if (eof || fread(p, 188, 1, in) != 1) {
				eof = true;
				for (int i = 0; i < 188; i++) p[i] = 0xff;
				p[0] = 0x47, p[1] = 0x1f, p[2] = 0xff, p[3] = 0x10;
			}
		});
		std::vector<int16_t> iq;
		ip.process(s.data(), s.size(), 0.35f, iq);
		/* noise relative to symbol energy (Es/N0) */
		float sg = 0.35f * 32767 * (float)std::sqrt(osr / std::pow(10, snr / 10) / 2);
		for (auto &x : iq) {
			pk = std::max(pk, (double)std::abs(x));
			pw += (double)x * x;
			if (snr < 99) x = (int16_t)std::max(-32767.f, std::min(32767.f, x * .5f + nd(rng) * sg * .5f));
		}
		ns += iq.size() / 2;
		fwrite(iq.data(), 2, iq.size(), out);
	}
	fprintf(stderr, "%s %s: %.1f kbit/s @333k, rms %.3f peak-component %.3f clipped %llu\n",
		fec ? "DVB-S QPSK" : dvbs2::find_modcod(cfg.modcod)->modulation, fec ? fec->name : dvbs2::find_modcod(cfg.modcod)->fec,
		(fec ? dvbs::ts_bitrate(*fec, 333000) : cfg.ts_bitrate(333000)) / 1e3, sqrt(pw / ns) / 32767, pk / 32767,
		(unsigned long long)ip.clipped());
	fclose(out);
}
