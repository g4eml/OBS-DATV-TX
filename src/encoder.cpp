/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "encoder.h"
#include <cstdlib>
#include <cstring>

/* In the order that "auto" tries them. The software encoders give the best
 * picture at low bit rates. */
static const VideoCodecInfo known_h265[] = {
	{"libx265", "x265 (software)"},
	{"hevc_nvenc", "NVIDIA NVENC"},
	{"hevc_amf", "AMD AMF"},
	{"hevc_videotoolbox", "Apple VideoToolbox"},
	{"hevc_qsv", "Intel Quick Sync"},
	{"hevc_mf", "Windows Media Foundation (Intel / AMD / other GPU)"},
};
static const VideoCodecInfo known_h264[] = {
	{"libx264", "x264 (software, needs no graphics card)"},
	{"h264_nvenc", "NVIDIA NVENC"},
	{"h264_amf", "AMD AMF"},
	{"h264_videotoolbox", "Apple VideoToolbox"},
	{"h264_qsv", "Intel Quick Sync"},
	{"h264_mf", "Windows Media Foundation (Intel / AMD / other GPU)"},
};

std::vector<VideoCodecInfo> available_video_codecs(bool h264)
{
	std::vector<VideoCodecInfo> r;
	for (auto &k : h264 ? known_h264 : known_h265)
		if (avcodec_find_encoder_by_name(k.name))
			r.push_back(k);
	return r;
}

static std::string av_err(int e)
{
	char b[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(e, b, sizeof(b));
	return b;
}

/* ---- video ------------------------------------------------------------ */

bool VideoEncoder::try_open(const AVCodec *codec, std::string &err)
{
	close();
	const std::string n = codec->name;
	ctx_ = avcodec_alloc_context3(codec);
	pkt_ = av_packet_alloc();
	const int64_t vbv = (int64_t)cfg_.bitrate * cfg_.vbv_ms / 1000;

	ctx_->width = cfg_.width;
	ctx_->height = cfg_.height;
	ctx_->time_base = {1, cfg_.fps};
	ctx_->framerate = {cfg_.fps, 1};
	ctx_->sample_aspect_ratio = {1, 1};
	ctx_->pix_fmt = n == "libx265" || n == "libx264" ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
	ctx_->bit_rate = cfg_.bitrate;
	ctx_->rc_max_rate = cfg_.bitrate;
	ctx_->rc_buffer_size = (int)vbv;
	ctx_->gop_size = std::max(1, (int)(cfg_.fps * cfg_.keyint_sec + 0.5));
	ctx_->max_b_frames = 0;
	ctx_->color_range = AVCOL_RANGE_MPEG;
	ctx_->color_primaries = AVCOL_PRI_BT709;
	ctx_->color_trc = AVCOL_TRC_BT709;
	ctx_->colorspace = AVCOL_SPC_BT709;

	auto set = [&](const char *k, const std::string &v) { av_opt_set(ctx_->priv_data, k, v.c_str(), 0); };
	const int e = cfg_.effort;
	if (n == "libx265") {
		set("preset", e == 0 ? "veryfast" : e == 1 ? "medium" : "slow");
		set("x265-params", "log-level=error:info=0:aud=1:repeat-headers=1:open-gop=0:scenecut=0"
				   ":bframes=0:rc-lookahead=" + std::to_string(std::min(cfg_.fps / 2, 20)) +
				   ":vbv-maxrate=" + std::to_string(cfg_.bitrate / 1000) +
				   ":vbv-bufsize=" + std::to_string(vbv / 1000));
	} else if (n == "libx264") {
		set("preset", e == 0 ? "veryfast" : e == 1 ? "medium" : "slow");
		set("profile", "high");
		set("aud", "1");
		set("x264-params", "scenecut=0:open-gop=0:rc-lookahead=" + std::to_string(std::min(cfg_.fps / 2, 20)));
	} else if (n == "hevc_nvenc" || n == "h264_nvenc") {
		set("preset", e == 0 ? "p3" : e == 1 ? "p5" : "p7");
		set("tune", "ll");
		set("rc", "cbr");
		set("multipass", e == 0 ? "disabled" : "fullres");
		set("spatial_aq", "1");
		set("aud", "1");
	} else if (n == "hevc_amf" || n == "h264_amf") {
		set("usage", "transcoding");
		set("quality", e == 0 ? "speed" : e == 1 ? "balanced" : "quality");
		set("rc", "cbr");
		set("enforce_hrd", "1");
		if (!cfg_.h264) /* H.264 has no such option */
			set("header_insertion_mode", "idr");
		set("aud", "1");
	} else if (n == "hevc_qsv" || n == "h264_qsv") {
		set("preset", e == 0 ? "veryfast" : e == 1 ? "medium" : "veryslow");
		set("aud", "1");
	} else if (n == "hevc_mf" || n == "h264_mf") {
		set("rate_control", "cbr");
		set("scenario", "live_streaming");
		set("hw_encoding", "1");
	} else if (n == "hevc_videotoolbox" || n == "h264_videotoolbox") {
		set("realtime", "1");
	}

	int r = avcodec_open2(ctx_, codec, nullptr);
	if (r < 0) {
		err += std::string(err.empty() ? "" : "; ") + codec->name + ": " + av_err(r);
		close();
		return false;
	}
	return true;
}

bool VideoEncoder::open(const Config &cfg, std::string &err)
{
	cfg_ = cfg;
	params_.clear();
	std::string errs;
	const auto list = available_video_codecs(cfg.h264);
	bool chosen = false; /* a choice made for the other format counts as auto */
	for (auto &k : list)
		chosen |= cfg.codec == k.name;
	if (!chosen) {
		for (auto &k : list)
			if (try_open(avcodec_find_encoder_by_name(k.name), errs))
				return true;
	} else if (const AVCodec *c = avcodec_find_encoder_by_name(cfg.codec.c_str())) {
		if (try_open(c, errs))
			return true;
	}
	err = std::string("No working ") + (cfg.h264 ? "H.264" : "H.265") + " encoder found" + (errs.empty() ? "" : " (" + errs + ")");
	return false;
}

void VideoEncoder::close()
{
	avcodec_free_context(&ctx_);
	av_packet_free(&pkt_);
}

struct Nal {
	const uint8_t *p; /* first byte after the start code */
	size_t size;
	int type;
};

static std::vector<Nal> split_annexb(const uint8_t *d, size_t n, bool h264)
{
	std::vector<Nal> v;
	size_t i = 0, start = 0;
	bool open = false;
	auto finish = [&](size_t end) {
		while (end > start && d[end - 1] == 0)
			end--;
		if (open && end > start + 1)
			v.push_back({d + start, end - start, h264 ? d[start] & 0x1F : (d[start] >> 1) & 0x3F});
	};
	while (i + 3 <= n) {
		if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
			finish(i);
			start = i += 3;
			open = true;
		} else {
			i++;
		}
	}
	finish(n);
	return v;
}

/* Normalises an access unit so a receiver can join at any key frame:
 * AUD first, parameter sets in front of every random access picture. */
static void append_nal(std::vector<uint8_t> &o, const Nal &n)
{
	static const uint8_t sc[4] = {0, 0, 0, 1};
	o.insert(o.end(), sc, sc + 4);
	o.insert(o.end(), n.p, n.p + n.size);
}

bool VideoEncoder::encode(AVFrame *frame, const Sink &sink)
{
	const bool h264 = cfg_.h264;
	auto is_key = [h264](int t) { return h264 ? t == 5 : t >= 16 && t <= 21; };
	auto is_param = [h264](int t) { return h264 ? t == 7 || t == 8 : t >= 32 && t <= 34; };
	int r = avcodec_send_frame(ctx_, frame);
	if (r < 0 && r != AVERROR_EOF)
		return false;
	for (;;) {
		r = avcodec_receive_packet(ctx_, pkt_);
		if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
			return true;
		if (r < 0)
			return false;

		auto nals = split_annexb(pkt_->data, pkt_->size, h264);
		bool irap = false, has_params = false;
		std::vector<uint8_t> ps;
		for (auto &n : nals) {
			if (is_key(n.type))
				irap = true;
			if (n.type == (h264 ? 7 : 32)) /* SPS or VPS */
				has_params = true;
			if (is_param(n.type))
				append_nal(ps, n);
		}
		if (has_params)
			params_ = ps;
		if (params_.empty() && ctx_->extradata_size > 4)
			for (auto &n : split_annexb(ctx_->extradata, ctx_->extradata_size, h264))
				if (is_param(n.type))
					append_nal(params_, n);

		static const uint8_t aud265[7] = {0, 0, 0, 1, 0x46, 0x01, 0x50}, aud264[6] = {0, 0, 0, 1, 0x09, 0xF0};
		if (h264)
			au_.assign(aud264, aud264 + 6);
		else
			au_.assign(aud265, aud265 + 7);
		if (irap && !has_params)
			au_.insert(au_.end(), params_.begin(), params_.end());
		for (auto &n : nals)
			if (n.type != (h264 ? 9 : 35))
				append_nal(au_, n);

		int64_t dts = pkt_->dts == AV_NOPTS_VALUE ? pkt_->pts : pkt_->dts;
		sink(au_.data(), au_.size(), pkt_->pts, dts, irap);
		av_packet_unref(pkt_);
	}
}

/* ---- audio ------------------------------------------------------------ */

bool AudioEncoder::open(int channels, int bitrate, std::string &err)
{
	close();
	channels_ = channels;
	rate_ = sample_rate_for(bitrate);
	const AVCodec *c = avcodec_find_encoder_by_name("aac");
	if (!c) {
		err = "FFmpeg has no AAC encoder";
		return false;
	}
	ctx_ = avcodec_alloc_context3(c);
	ctx_->sample_rate = rate_;
	ctx_->sample_fmt = AV_SAMPLE_FMT_FLTP;
	ctx_->bit_rate = bitrate;
	ctx_->time_base = {1, rate_};
	/* The default method overshoots by up to 60 % at low rates */
	if (bitrate < 24000)
		av_opt_set(ctx_->priv_data, "aac_coder", "fast", 0);
	av_channel_layout_default(&ctx_->ch_layout, channels);
	int r = avcodec_open2(ctx_, c, nullptr);
	if (r < 0) {
		err = "AAC: " + av_err(r);
		close();
		return false;
	}
	pkt_ = av_packet_alloc();
	frame_ = av_frame_alloc();
	frame_->nb_samples = ctx_->frame_size;
	frame_->format = ctx_->sample_fmt;
	frame_->sample_rate = rate_;
	av_channel_layout_copy(&frame_->ch_layout, &ctx_->ch_layout);
	fill_ = 0;
	started_ = false;
	if (av_frame_get_buffer(frame_, 0) < 0) {
		err = "AAC: out of memory";
		return false;
	}
	return true;
}

void AudioEncoder::close()
{
	avcodec_free_context(&ctx_);
	av_frame_free(&frame_);
	av_packet_free(&pkt_);
}

void AudioEncoder::encode(const float *const *planes, uint32_t frames, int64_t ts_ns, const Sink &sink)
{
	int64_t in_pos = samples_ + fill_;
	if (!started_ || std::llabs(base_ns_ + to_ns(in_pos) - ts_ns) > 70000000) {
		/* First block, or the audio clock jumped: re-anchor */
		base_ns_ = ts_ns - to_ns(in_pos);
		started_ = true;
	}
	uint32_t pos = 0;
	while (pos < frames) {
		int n = std::min<int>((int)(frames - pos), ctx_->frame_size - fill_);
		if (fill_ == 0 && av_frame_make_writable(frame_) < 0)
			return;
		for (int c = 0; c < channels_; c++)
			memcpy((float *)frame_->data[c] + fill_, planes[c] + pos, n * sizeof(float));
		fill_ += n;
		pos += n;
		if (fill_ < ctx_->frame_size)
			break;
		frame_->pts = samples_;
		samples_ += fill_;
		fill_ = 0;
		if (avcodec_send_frame(ctx_, frame_) < 0)
			return;
		while (avcodec_receive_packet(ctx_, pkt_) == 0) {
			size_t len = pkt_->size + 7;
			const int sr = rate_ == 48000 ? 3 : rate_ == 24000 ? 6 : 8;
			uint8_t h[7] = {0xFF, 0xF1, (uint8_t)(1 << 6 | sr << 2 | channels_ >> 2),
					(uint8_t)((channels_ & 3) << 6 | len >> 11), (uint8_t)(len >> 3),
					(uint8_t)((len & 7) << 5 | 0x1F), 0xFC};
			out_.assign(h, h + 7);
			out_.insert(out_.end(), pkt_->data, pkt_->data + pkt_->size);
			sink(out_.data(), out_.size(), base_ns_ + to_ns(pkt_->pts));
			av_packet_unref(pkt_);
		}
	}
}
