/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <obs-module.h>
#include <string>

#define DATV_OUTPUT_ID "datv_tx_output"
#define VERSION "1.5.2"

#define plog(level, fmt, ...) blog(level, "[datv-tx] " fmt, ##__VA_ARGS__)

/* Setting names, shared by the output and the control window */
#define S_CALL "callsign"
#define S_PROVIDER "provider"
#define S_MODE "mode" /* pluto, udp (F5OEO firmware), hackrf, lime, muntjac (see radio.cpp), stream, tsfile, iqfile */
#define S_URI "uri"
#define S_HACKRF_SERIAL "hackrf_serial"
#define S_HACKRF_AMP "hackrf_amp"
#define S_LIME_SERIAL "lime_serial"
#define S_MUNTJAC_PORT "muntjac_port" /* or its serial number */
#define S_CHANNEL "channel" /* its frequency in MHz, 0: other */
#define S_CHANNEL_TEXT "channel_text" /* the channel list while it is edited in the window, never saved with the settings */
#define S_FREQ "freq_mhz"
#define S_UPCONV "upconverter" /* none, below, above (where the LO is) */
#define S_LO "upconverter_lo_mhz"
#define S_GAIN "gain_db"
#define S_PTT "gpo0_ptt"
#define S_SR "symbol_rate_ks"
#define S_STANDARD "standard"     /* DVB-S2, DVB-S (QPSK, roll-off 0.35) */
#define S_MODULATION "modulation" /* QPSK, 8PSK */
#define S_FEC "fec"               /* 1/4 ... 9/10, DVB-S 1/2 ... 7/8 */
#define S_OLD_MODCOD "modcod"     /* up to 0.4.1: both in one number */
#define S_FRAME "short_frames"
#define S_PILOTS "pilots"
#define S_ROLLOFF "rolloff"
#define S_FORMAT "video_format" /* h265, h264 */
#define S_CODEC "video_codec"
#define S_SIZE "video_size"
#define S_FPS "fps"
#define S_EFFORT "effort"
#define S_VAUTO "video_auto"
#define S_VRATE "video_kbps"
#define S_ARATE "audio_kbps"
#define S_STEREO "stereo"
#define S_TRACK "audio_track"
#define S_DELAY "delay_ms"
#define S_HOST "udp_host"
#define S_PORT "udp_port"
/* Mode "stream": UDP to a device we do not control */
#define S_STREAM_HOST "stream_host"
#define S_STREAM_PORT "stream_port"
#define S_STREAM_AUTO "stream_auto" /* rate from the modulation settings */
#define S_STREAM_RATE "stream_kbps"
#define S_FILE "file"

void register_datv_output();
void output_defaults(obs_data_t *s);
/* Live changes while transmitting */
void output_set_gain(obs_output_t *output, double gain_db);
/* True from the start request until the transmitter is off, connecting included */
bool output_running(obs_output_t *output);
void output_stop(obs_output_t *output);
enum class Phase { Idle, Connecting, OnAir, Stopping };
Phase output_phase(obs_output_t *output);
/* Called from any thread when the phase changes. failed: it ended in an error */
extern void (*output_phase_changed)(bool failed);
std::string output_status(obs_output_t *output);

struct RatePlan {
	bool valid = false;
	double channel = 0; /* net bit rate of the channel; 0 if we do not know the channel */
	double mux = 0;     /* rate produced by the multiplexer */
	int video = 0, audio = 0;
	int rolloff_pct = 0;
};
RatePlan plan_rates(obs_data_t *s);

struct FreqPlan {
	double air = 0, radio = 0; /* MHz, on the air and at the output of the radio */
	bool converted = false;
	bool invert = false; /* LO above the output mirrors the spectrum */
	std::string error;   /* empty if usable */
};
FreqPlan plan_frequency(obs_data_t *s);
/* True if the stream rate is entered by hand, so the modulation settings are not used */
bool stream_rate_by_hand(obs_data_t *s);
/* Why the chosen radio cannot transmit the chosen modulation, or empty */
std::string radio_limit(obs_data_t *s);
/* A mode the F5OEO firmware is known to send badly, or empty */
std::string firmware_warning(obs_data_t *s);
