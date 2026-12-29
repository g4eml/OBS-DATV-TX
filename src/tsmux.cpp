/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "tsmux.h"
#include <algorithm>
#include <cmath>
#include <cstring>

static const size_t PES_HEADER = 14; /* with PTS */
static const double MAX_AUDIO_GROUP_SEC = 0.22;

static uint32_t crc32_mpeg(const std::vector<uint8_t> &d)
{
	uint32_t c = 0xFFFFFFFF;
	for (uint8_t b : d) {
		c ^= (uint32_t)b << 24;
		for (int i = 0; i < 8; i++)
			c = (c << 1) ^ ((c & 0x80000000u) ? 0x04C11DB7u : 0);
	}
	return c;
}

/* Fills in section_length and appends the CRC */
static void finish_section(std::vector<uint8_t> &s)
{
	size_t len = s.size() - 3 + 4;
	s[1] = (uint8_t)((s[1] & 0xF0) | (len >> 8));
	s[2] = (uint8_t)len;
	uint32_t c = crc32_mpeg(s);
	for (int i = 3; i >= 0; i--)
		s.push_back((uint8_t)(c >> (8 * i)));
}

/* At most 40 bytes, cut between characters. Text beyond ASCII is marked as
 * UTF-8 (EN 300 468 Annex A). */
static std::string dvb_text(std::string s)
{
	if (s.size() > 40) {
		size_t n = 40;
		while (n && ((unsigned char)s[n] & 0xC0) == 0x80)
			n--;
		s.resize(n);
	}
	for (unsigned char c : s)
		if (c >= 0x80)
			return "\x15" + s;
	return s;
}

AudioPacking plan_audio(int bitrate, int rate)
{
	const double frame_sec = 1024.0 / rate;
	/* The encoder runs somewhat above its target. 7: ADTS header */
	const double frame = bitrate / 8.0 * frame_sec * 1.15 + 7;
	AudioPacking best = {0, 0, 1e12};
	for (int packets = 1; packets <= 12; packets++) {
		int n = (int)((184 * packets - (double)PES_HEADER) / frame);
		n = std::min(n, (int)(MAX_AUDIO_GROUP_SEC / frame_sec));
		if (n < 1)
			continue;
		const double cost = packets * 1504 / (n * frame_sec);
		if (cost < best.ts_bitrate)
			best = {packets, n, cost};
	}
	return best;
}

/* Packets from one PCR to the next. Many analysers check the 40 ms that DVB
 * recommends; MPEG allows 100 ms. A PCR packet carries video only, so at the
 * lowest rates at least two of three packets are left for audio and tables, as long as
 * that stays within 80 ms. */
static uint64_t pcr_slots(double ts_bitrate)
{
	const double slot = 188 * 8 / ts_bitrate;
	const uint64_t wanted = (uint64_t)(0.036 / slot), longest = (uint64_t)(0.08 / slot);
	return std::max<uint64_t>(1, std::max(wanted, std::min<uint64_t>(3, longest)));
}

int auto_video_bitrate(double ts, int audio_bitrate, int audio_rate, double fps)
{
	/* A few percent in hand for encoders that overshoot */
	double avail = ts * 0.95;
	avail -= 2 * 1504 / 0.4 + 1504;      /* PAT, PMT, SDT */
	avail -= ts / 1504 / (double)pcr_slots(ts) * 8 * 8; /* PCR */
	avail -= plan_audio(audio_bitrate, audio_rate).ts_bitrate;
	avail = avail * 184 / 188;           /* TS headers */
	avail -= fps * 8 * (19 + 92);        /* PES header, tail stuffing */
	return std::max(0, (int)(avail / 1000) * 1000);
}

TsMux::TsMux(const Config &cfg) : cfg_(cfg)
{
	slot27_ = 188 * 8 * 27e6 / cfg.ts_bitrate;
	audio_limit_ = 184 * plan_audio(cfg.audio_bitrate, cfg.audio_rate).packets - PES_HEADER;
	const uint16_t tsid = 1, sid = 1, onid = 1;

	pat_ = {0x00, 0xB0, 0, (uint8_t)(tsid >> 8), (uint8_t)tsid, 0xC1, 0, 0, (uint8_t)(sid >> 8), (uint8_t)sid,
		(uint8_t)(0xE0 | (cfg.pmt_pid >> 8)), (uint8_t)cfg.pmt_pid};
	finish_section(pat_);

	pmt_ = {0x02, 0xB0, 0, (uint8_t)(sid >> 8), (uint8_t)sid, 0xC1, 0, 0,
		(uint8_t)(0xE0 | (cfg.video_pid >> 8)), (uint8_t)cfg.video_pid, 0xF0, 0};
	const uint8_t vhi = (uint8_t)(0xE0 | (cfg.video_pid >> 8)), vlo = (uint8_t)cfg.video_pid;
	if (cfg.h264)
		pmt_.insert(pmt_.end(), {0x1B, vhi, vlo, 0xF0, 0});
	else /* with registration descriptor */
		pmt_.insert(pmt_.end(), {0x24, vhi, vlo, 0xF0, 6, 0x05, 4, 'H', 'E', 'V', 'C'});
	/* AAC in ADTS */
	pmt_.insert(pmt_.end(), {0x0F, (uint8_t)(0xE0 | (cfg.audio_pid >> 8)), (uint8_t)cfg.audio_pid, 0xF0, 0});
	finish_section(pmt_);

	std::string prov = dvb_text(cfg.provider), name = dvb_text(cfg.service_name);
	uint8_t dlen = (uint8_t)(3 + prov.size() + name.size());
	sdt_ = {0x42, 0xF0, 0, (uint8_t)(tsid >> 8), (uint8_t)tsid, 0xC1, 0, 0, (uint8_t)(onid >> 8), (uint8_t)onid,
		0xFF, (uint8_t)(sid >> 8), (uint8_t)sid, 0xFC, 0x80, (uint8_t)(dlen + 2), 0x48, dlen, 0x01,
		(uint8_t)prov.size()};
	sdt_.insert(sdt_.end(), prov.begin(), prov.end());
	sdt_.push_back((uint8_t)name.size());
	sdt_.insert(sdt_.end(), name.begin(), name.end());
	finish_section(sdt_);
}

static int64_t ns_to_27(int64_t ns)
{
	return ns / 1000 * 27 + (ns % 1000) * 27 / 1000;
}

static void put_ts(std::vector<uint8_t> &o, int tag, uint64_t t90)
{
	o.push_back((uint8_t)(tag << 4 | ((t90 >> 30) & 7) << 1 | 1));
	o.push_back((uint8_t)(t90 >> 22));
	o.push_back((uint8_t)(((t90 >> 15) & 0x7F) << 1 | 1));
	o.push_back((uint8_t)(t90 >> 7));
	o.push_back((uint8_t)((t90 & 0x7F) << 1 | 1));
}

static std::vector<uint8_t> pes_header(uint8_t stream_id, int64_t pts27, int64_t dts27, size_t payload)
{
	uint64_t pts = (uint64_t)(pts27 / 300), dts = (uint64_t)(dts27 / 300);
	bool both = pts != dts;
	std::vector<uint8_t> h = {0, 0, 1, stream_id, 0, 0, 0x84, (uint8_t)(both ? 0xC0 : 0x80),
				  (uint8_t)(both ? 10 : 5)};
	put_ts(h, both ? 3 : 2, pts);
	if (both)
		put_ts(h, 1, dts);
	size_t len = h.size() - 6 + payload;
	if (stream_id != 0xE0 && len <= 0xFFFF) { /* video: unbounded */
		h[4] = (uint8_t)(len >> 8);
		h[5] = (uint8_t)len;
	}
	return h;
}

void TsMux::push_video(const uint8_t *data, size_t size, int64_t pts_ns, int64_t dts_ns, bool key)
{
	std::lock_guard<std::mutex> g(lock_);
	if (skip_to_key_) {
		if (!key) {
			stats_.video_dropped++;
			return;
		}
		skip_to_key_ = false;
	}
	Pes p;
	int64_t dts27 = ns_to_27(dts_ns);
	if (!clock_running_) {
		if (!key)
			return;
		clock_running_ = true;
		stc_ = (double)dts27 - cfg_.delay_ms * 27000.0;
		next_pcr_ = slot_;
	}
	p.data = pes_header(0xE0, ns_to_27(pts_ns), dts27, size);
	p.data.insert(p.data.end(), data, data + size);
	p.dts27 = dts27;
	p.key = key;

	/* If the link has fallen hopelessly behind, resume at a key frame */
	if (!video_.empty() && (double)video_.front().dts27 < stc_ - 0.3 * 27e6) {
		size_t keep = video_.front().pos ? 1 : 0; /* finish a started picture */
		stats_.video_dropped += video_.size() - keep;
		video_.resize(keep);
		if (!key) {
			stats_.video_dropped++;
			skip_to_key_ = true;
			return;
		}
	}
	video_.push_back(std::move(p));
}

void TsMux::push_audio(const uint8_t *adts, size_t size, int64_t pts_ns)
{
	std::lock_guard<std::mutex> g(lock_);
	if (!clock_running_)
		return;
	/* Keep each group within its planned number of packets */
	if (audio_acc_frames_ && audio_acc_.data.size() + size > audio_limit_)
		flush_audio();
	if (!audio_acc_frames_)
		audio_acc_pts_ = ns_to_27(pts_ns);
	audio_acc_.data.insert(audio_acc_.data.end(), adts, adts + size);
	audio_acc_frames_++;
	if ((audio_acc_frames_ + 1) * 1024.0 / cfg_.audio_rate > MAX_AUDIO_GROUP_SEC)
		flush_audio();
}

void TsMux::flush_audio()
{
	Pes p;
	p.dts27 = audio_acc_pts_;
	p.data = pes_header(0xC0, p.dts27, p.dts27, audio_acc_.data.size());
	p.data.insert(p.data.end(), audio_acc_.data.begin(), audio_acc_.data.end());
	audio_acc_.data.clear();
	audio_acc_frames_ = 0;
	while (audio_.size() > 50)
		audio_.pop_back();
	audio_.push_back(std::move(p));
}

/* The STC advances with the transmitted bits. A very slow correction keeps
 * it following the PC clock that stamps the pictures, so the delay does not
 * creep over hours when the two crystals differ. */
void TsMux::update_clock(int64_t now27)
{
	if (!clock_running_)
		return;
	stc_ += slot27_ * (1 + adj_);
	const double t = ++clock_slots_ * slot27_ / 27e6;
	const double err = ((double)now27 - stc_) - ref_;
	if (t < 2)
		return;
	if (t < 8) { /* learn the normal offset, averaged over buffer bursts */
		ref_count_++;
		ref_ += err / (double)ref_count_;
		return;
	}
	err_lp_ += (err - err_lp_) * std::min(1.0, slot27_ / (10 * 27e6));
	adj_ = std::max(-100e-6, std::min(100e-6, err_lp_ / (30 * 27e6)));
	if (std::fabs(err_lp_) > 27e6) { /* a second out: the machine slept */
		stc_ += err;
		err_lp_ = adj_ = 0;
		discontinuity_ = true;
	}
}

void TsMux::put_pcr(uint8_t *p)
{
	/* 48 bits: base(33) reserved(6) extension(9) */
	uint64_t v = (uint64_t)std::max(0.0, stc_);
	uint64_t base = (v / 300) & 0x1FFFFFFFFULL, ext = v % 300;
	p[0] = (uint8_t)(base >> 25);
	p[1] = (uint8_t)(base >> 17);
	p[2] = (uint8_t)(base >> 9);
	p[3] = (uint8_t)(base >> 1);
	p[4] = (uint8_t)((base & 1) << 7 | 0x7E | ext >> 8);
	p[5] = (uint8_t)ext;
}

void TsMux::send_section(uint8_t *pkt, uint16_t pid, uint8_t &cc, const std::vector<uint8_t> &s)
{
	memset(pkt, 0xFF, 188);
	pkt[0] = 0x47;
	pkt[1] = (uint8_t)(0x40 | pid >> 8);
	pkt[2] = (uint8_t)pid;
	pkt[3] = (uint8_t)(0x10 | (cc++ & 15));
	pkt[4] = 0;
	memcpy(pkt + 5, s.data(), std::min<size_t>(s.size(), 183));
}

void TsMux::send_pes(uint8_t *pkt, uint16_t pid, uint8_t &cc, std::deque<Pes> &q, bool pcr)
{
	Pes *p = q.empty() ? nullptr : &q.front();
	const bool start = p && p->pos == 0;
	const bool rai = start && p->key;
	const size_t left = p ? p->data.size() - p->pos : 0;

	size_t af = 0; /* adaptation field size, including its length byte */
	if (pcr)
		af = 8;
	else if (rai)
		af = 2;
	size_t payload = std::min(left, 184 - af);
	const size_t stuff = 184 - af - payload;
	af += stuff;

	pkt[0] = 0x47;
	pkt[1] = (uint8_t)((start ? 0x40 : 0) | pid >> 8);
	pkt[2] = (uint8_t)pid;
	pkt[3] = (uint8_t)((af ? 0x20 : 0) | (payload ? 0x10 : 0) | ((payload ? cc++ : cc + 15) & 15));
	if (af) {
		memset(pkt + 4, 0xFF, af);
		pkt[4] = (uint8_t)(af - 1);
		if (af > 1) {
			pkt[5] = (uint8_t)((rai ? 0x40 : 0) | (pcr ? 0x10 : 0));
			if (pcr) {
				if (discontinuity_)
					pkt[5] |= 0x80;
				discontinuity_ = false;
				put_pcr(pkt + 6);
			}
		}
	}
	if (payload) {
		memcpy(pkt + 4 + af, p->data.data() + p->pos, payload);
		p->pos += payload;
		if (p->pos == p->data.size())
			q.pop_front();
	}
}

void TsMux::next_packet(uint8_t *pkt, int64_t now_ns)
{
	std::lock_guard<std::mutex> g(lock_);
	update_clock(ns_to_27(now_ns));
	const uint64_t slot = slot_++;
	stats_.packets++;
	auto after = [&](double sec) { return slot + std::max<uint64_t>(1, (uint64_t)(sec * 27e6 / slot27_)); };

	if (clock_running_ && slot >= next_pcr_) {
		next_pcr_ = slot + pcr_slots(cfg_.ts_bitrate);
		send_pes(pkt, cfg_.video_pid, cc_video_, video_, true);
		return;
	}
	if (slot >= next_pat_) {
		if (cc_pat_ == cc_pmt_) {
			send_section(pkt, 0, cc_pat_, pat_);
		} else {
			send_section(pkt, cfg_.pmt_pid, cc_pmt_, pmt_);
			next_pat_ = after(0.4);
		}
		return;
	}
	if (slot >= next_sdt_) {
		next_sdt_ = after(1.0);
		send_section(pkt, 17, cc_sdt_, sdt_);
		return;
	}
	/* Audio is small: send it a little ahead of time, before video */
	if (!audio_.empty() &&
	    (double)audio_.front().dts27 < stc_ + std::min(cfg_.delay_ms, 400) * 27000.0) {
		send_pes(pkt, cfg_.audio_pid, cc_audio_, audio_, false);
		return;
	}
	if (!video_.empty()) {
		const double margin = ((double)video_.front().dts27 - stc_) / 27000.0;
		const size_t before = video_.size();
		send_pes(pkt, cfg_.video_pid, cc_video_, video_, false);
		if (video_.size() != before) {
			stats_.margin_ms = margin;
			if (margin < 0)
				stats_.video_late++;
		}
		return;
	}
	stats_.null_packets++;
	memset(pkt, 0xFF, 188);
	pkt[0] = 0x47;
	pkt[1] = 0x1F;
	pkt[3] = 0x10;
}

TsMux::Stats TsMux::stats()
{
	std::lock_guard<std::mutex> g(lock_);
	return stats_;
}
