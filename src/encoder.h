/*
 * H.265 / H.264 and AAC encoding through the FFmpeg libraries that ship with OBS.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct VideoCodecInfo {
	const char *name;  /* FFmpeg encoder name */
	const char *label; /* shown to the user */
};
/* Encoders present in this FFmpeg build (the hardware may still be missing) */
std::vector<VideoCodecInfo> available_video_codecs(bool h264);

class VideoEncoder {
public:
	struct Config {
		bool h264 = false; /* otherwise H.265 */
		std::string codec = "auto";
		int width = 1280, height = 720, fps = 25;
		int bitrate = 300000;
		int vbv_ms = 700;
		double keyint_sec = 2;
		int effort = 1; /* 0 fast, 1 balanced, 2 best */
	};
	/* pts/dts are frame numbers; data is one Annex B access unit */
	using Sink = std::function<void(const uint8_t *data, size_t size, int64_t pts, int64_t dts, bool key)>;

	~VideoEncoder() { close(); }
	bool open(const Config &cfg, std::string &err);
	void close();
	AVPixelFormat pix_fmt() const { return ctx_->pix_fmt; }
	const char *codec_name() const { return ctx_->codec->name; }
	/* frame == nullptr flushes */
	bool encode(AVFrame *frame, const Sink &sink);

private:
	bool try_open(const AVCodec *codec, std::string &err);
	Config cfg_;
	AVCodecContext *ctx_ = nullptr;
	AVPacket *pkt_ = nullptr;
	std::vector<uint8_t> params_, au_;
};

class AudioEncoder {
public:
	/* Low bit rates sound better at a lower sampling rate */
	static int sample_rate_for(int bitrate) { return bitrate <= 12000 ? 16000 : bitrate < 24000 ? 24000 : 48000; }
	using Sink = std::function<void(const uint8_t *adts, size_t size, int64_t pts_ns)>;
	~AudioEncoder() { close(); }
	bool open(int channels, int bitrate, std::string &err);
	void close();
	void encode(const float *const *planes, uint32_t frames, int64_t ts_ns, const Sink &sink);

private:
	int64_t to_ns(int64_t samples) const
	{
		return samples / rate_ * 1000000000 + samples % rate_ * 1000000000 / rate_;
	}
	int channels_ = 1, rate_ = 48000;
	AVCodecContext *ctx_ = nullptr;
	AVFrame *frame_ = nullptr;
	AVPacket *pkt_ = nullptr;
	int fill_ = 0;
	int64_t samples_ = 0, base_ns_ = 0;
	bool started_ = false;
	std::vector<uint8_t> out_;
};
