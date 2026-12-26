/*
 * Pull-driven MPEG transport stream multiplexer for one H.265 or H.264 + AAC service.
 *
 * The transmitter asks for one packet per slot. When nothing is due a null
 * packet is returned, so the stream always fills the DVB-S2 channel exactly
 * and PCR is locked to the real transmission clock.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

class TsMux {
public:
	struct Config {
		std::string service_name;
		std::string provider = "Amateur TV";
		bool h264 = false;
		double ts_bitrate = 0; /* bits per second */
		int audio_bitrate = 32000, audio_rate = 48000; /* to plan the packing */
		int delay_ms = 1000;   /* capture to decode budget at the receiver */
		uint16_t pmt_pid = 32, video_pid = 256, audio_pid = 257;
	};
	struct Stats {
		uint64_t packets = 0, null_packets = 0;
		uint64_t video_late = 0, video_dropped = 0;
		double margin_ms = 0; /* time in hand before the last sent picture is due */
	};

	explicit TsMux(const Config &cfg);

	/* Timestamps are nanoseconds on the OBS clock. */
	void push_video(const uint8_t *data, size_t size, int64_t pts_ns, int64_t dts_ns, bool key);
	void push_audio(const uint8_t *adts, size_t size, int64_t pts_ns);

	/* now_ns: current time on the OBS clock */
	void next_packet(uint8_t *pkt, int64_t now_ns);

	Stats stats();

private:
	struct Pes {
		std::vector<uint8_t> data;
		size_t pos = 0;
		int64_t dts27 = 0;
		bool key = false;
	};
	void send_section(uint8_t *pkt, uint16_t pid, uint8_t &cc, const std::vector<uint8_t> &section);
	void send_pes(uint8_t *pkt, uint16_t pid, uint8_t &cc, std::deque<Pes> &q, bool pcr);
	void put_pcr(uint8_t *p);
	void update_clock(int64_t now27);

	Config cfg_;
	std::mutex lock_;
	std::vector<uint8_t> pat_, pmt_, sdt_;
	uint8_t cc_pat_ = 0, cc_pmt_ = 0, cc_sdt_ = 0, cc_video_ = 0, cc_audio_ = 0;
	std::deque<Pes> video_, audio_;
	Pes audio_acc_;
	int audio_acc_frames_ = 0;
	size_t audio_limit_ = 0;
	void flush_audio();
	int64_t audio_acc_pts_ = 0;
	bool skip_to_key_ = false;

	double slot27_;
	uint64_t slot_ = 0;
	uint64_t next_pat_ = 0, next_sdt_ = 0, next_pcr_ = 0;
	bool clock_running_ = false, discontinuity_ = false;
	double stc_ = 0, adj_ = 0, err_lp_ = 0, ref_ = 0;
	uint64_t clock_slots_ = 0, ref_count_ = 0;
	Stats stats_;
};

/* How AAC frames are grouped. Each group is padded to whole packets, so at low
 * rates the grouping decides how much of the channel audio really costs. */
struct AudioPacking {
	int packets, frames;
	double ts_bitrate;
};
AudioPacking plan_audio(int audio_bitrate, int audio_rate);

/* Video bitrate that fits the channel next to audio, tables and overhead. */
int auto_video_bitrate(double ts_bitrate, int audio_bitrate, int audio_rate, double fps);
