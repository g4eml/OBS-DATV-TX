/*
 * Module entry, control window and hotkeys.
 *
 * The window is OBS's own properties dialog, opened on a hidden private
 * source. That avoids a Qt dependency, so one binary works whatever Qt
 * version OBS uses.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "controls_button.h"
#include "dvbs.h"
#include "encoder.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "output.h"
#include <obs-frontend-api.h>
#include <util/platform.h>

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_name(void)
{
	return "DATV Tx";
}
MODULE_EXPORT const char *obs_module_description(void)
{
	return "DVB-S and DVB-S2 amateur television transmitter for the ADALM-Pluto";
}

#define CONTROL_ID "datv_tx_control"

static obs_source_t *control = nullptr;
static obs_output_t *output = nullptr;
static obs_hotkey_pair_id hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;

/* ---- start / stop ----------------------------------------------------- */

static void refresh_window()
{
	if (control)
		obs_source_update_properties(control);
}

static bool tx_start()
{
	if (!output || !control || output_running(output))
		return true;
	obs_data_t *s = obs_source_get_settings(control);
	obs_output_update(output, s);
	obs_data_release(s);
	return obs_output_start(output);
}

static void tx_stop()
{
	if (output)
		output_stop(output);
}

/* ---- button in the Controls panel ------------------------------------- */

static std::atomic<bool> closing{false};
static bool from_button = false; /* UI thread only */

/* The text stays the same, the colour shows the state */
static void update_button()
{
	const char *red = "#b3261e", *amber = "#8a5a00";
	switch (output ? output_phase(output) : Phase::Idle) {
	case Phase::Idle: controls_button_set("DATV Tx", "Off air. Click to transmit.", nullptr); break;
	case Phase::Connecting: controls_button_set("DATV Tx", "Connecting. Click to cancel.", amber); break;
	case Phase::OnAir: controls_button_set("DATV Tx", "On air. Click to stop.", red); break;
	case Phase::Stopping: controls_button_set("DATV Tx", "Stopping.", amber); break;
	}
}

static void start_failed()
{
	/* The window shows the reason; without it the click would seem ignored */
	from_button = false;
	if (control && !closing)
		obs_frontend_open_source_properties(control);
}

static void on_button()
{
	if (!output)
		return;
	if (output_running(output)) {
		tx_stop();
	} else {
		from_button = true;
		if (!tx_start())
			start_failed();
	}
	update_button();
}

static void on_phase(bool failed)
{
	if (closing)
		return;
	obs_queue_task(
		OBS_TASK_UI,
		[](void *p) {
			if (closing)
				return;
			update_button();
			if (p && from_button)
				start_failed();
		},
		failed ? (void *)1 : nullptr, false);
}

static bool hk_start(void *, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed || output_running(output))
		return false;
	tx_start();
	return true;
}

static bool hk_stop(void *, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed || !output_running(output))
		return false;
	tx_stop();
	return true;
}

static void on_output_signal(void *, calldata_t *)
{
	refresh_window();
}

/* ---- settings file ---------------------------------------------------- */

static void save_settings()
{
	if (!control)
		return;
	char *dir = obs_module_config_path("");
	char *path = obs_module_config_path("settings.json");
	if (dir && path) {
		os_mkdirs(dir);
		obs_data_t *s = obs_source_get_settings(control);
		obs_data_t *file = obs_data_create();
		obs_data_apply(file, s);
		obs_data_array_t *a = nullptr, *b = nullptr;
		obs_hotkey_pair_save(hotkeys, &a, &b);
		if (a)
			obs_data_set_array(file, "hotkey_start", a);
		if (b)
			obs_data_set_array(file, "hotkey_stop", b);
		obs_data_array_release(a);
		obs_data_array_release(b);
		obs_data_save_json_safe(file, path, "tmp", "bak");
		obs_data_release(file);
		obs_data_release(s);
	}
	bfree(dir);
	bfree(path);
}

/* Up to 0.1.3 this plugin was called pluto-datv */
#define OLD_MODULE "pluto-datv"

struct FecOption {
	const char *name;
	double rate;
};

/* The code rates of a standard and modulation, ascending */
static std::vector<FecOption> fec_options(const std::string &standard, const std::string &modulation)
{
	std::vector<FecOption> list;
	auto add = [&](const char *name) {
		int k = 0, n = 1;
		sscanf(name, "%d/%d", &k, &n);
		list.push_back({name, (double)k / n});
	};
	if (standard == "DVB-S") {
		for (auto &f : dvbs::fecs())
			add(f.name);
	} else {
		for (auto &m : dvbs2::modcods())
			if (modulation == m.modulation)
				add(m.fec);
	}
	return list;
}

/* The same FEC if there is one, else the nearest lower one, else the lowest */
static std::string closest_fec(const std::vector<FecOption> &list, const std::string &fec)
{
	int k = 0, n = 1;
	if (sscanf(fec.c_str(), "%d/%d", &k, &n) != 2 || n <= 0)
		k = 0, n = 1;
	std::string best;
	for (auto &f : list)
		if (best.empty() || f.rate <= (double)k / n + 1e-9)
			best = f.name;
	return best;
}

/* Up to 0.4.1 modulation and FEC were one setting, the DVB-S2 MODCOD number */
static void split_modcod(obs_data_t *s)
{
	if (!obs_data_has_user_value(s, S_OLD_MODCOD))
		return;
	const int old = (int)obs_data_get_int(s, S_OLD_MODCOD);
	const dvbs2::ModCod *m = dvbs2::find_modcod(old);
	if (!m && old >= 18 && old <= 28) { /* 16APSK 2/3 to 9/10, 32APSK 3/4 to 9/10 */
		const char *fec = dvbs2::find_modcod(old < 24 ? old - 12 : old - 17)->fec; /* of QPSK */
		m = dvbs2::find_modcod("8PSK", closest_fec(fec_options("DVB-S2", "8PSK"), fec));
		plog(LOG_WARNING, "16APSK and 32APSK are no longer offered. Changed to %s %s", m->modulation, m->fec);
	}
	if (m && !obs_data_has_user_value(s, S_MODULATION) && !obs_data_has_user_value(s, S_FEC)) {
		obs_data_set_string(s, S_MODULATION, m->modulation);
		obs_data_set_string(s, S_FEC, m->fec);
	}
	obs_data_erase(s, S_OLD_MODCOD);
}

static obs_data_t *load_settings()
{
	char *path = obs_module_config_path("settings.json");
	obs_data_t *s = path ? obs_data_create_from_json_file_safe(path, "bak") : nullptr;
	if (!s && path) {
		std::string old = path;
		const size_t at = old.rfind("datv-tx");
		if (at != std::string::npos) {
			old.replace(at, strlen("datv-tx"), OLD_MODULE);
			if (os_file_exists(old.c_str()))
				s = obs_data_create_from_json_file(old.c_str());
			if (s)
				plog(LOG_INFO, "Settings taken over from %s", old.c_str());
		}
	}
	bfree(path);
	if (!s)
		s = obs_data_create();
	split_modcod(s);
	return s;
}

static std::string status_text()
{
	std::string s = output ? output_status(output) : "";
	if (obs_get_module(OLD_MODULE))
		s += "\nThe old version (" OLD_MODULE ") is still installed. Close OBS and delete its folder.";
	return s;
}

/* ---- the control window ----------------------------------------------- */

struct Channel {
	double uplink;
	const char *label;
};
/* QO-100 wideband transponder band plan, narrow DATV channels */
static const Channel channels[] = {
	{2403.25, "QO-100  1: up 2403.25, down 10492.75"},  {2403.75, "QO-100  2: up 2403.75, down 10493.25"},
	{2404.25, "QO-100  3: up 2404.25, down 10493.75"},  {2404.75, "QO-100  4: up 2404.75, down 10494.25"},
	{2405.25, "QO-100  5: up 2405.25, down 10494.75"},  {2405.75, "QO-100  6: up 2405.75, down 10495.25"},
	{2406.25, "QO-100  7: up 2406.25, down 10495.75"},  {2406.75, "QO-100  8: up 2406.75, down 10496.25"},
	{2407.25, "QO-100  9: up 2407.25, down 10496.75"},  {2407.75, "QO-100 10: up 2407.75, down 10497.25"},
	{2408.25, "QO-100 11: up 2408.25, down 10497.75"},  {2408.75, "QO-100 12: up 2408.75, down 10498.25"},
	{2409.25, "QO-100 13: up 2409.25, down 10498.75"},  {2409.75, "QO-100 14: up 2409.75, down 10499.25"},
	{0, "Other frequency"},
};

static std::string rate_text(obs_data_t *s)
{
	RatePlan r = plan_rates(s);
	if (!r.valid)
		return "Not a valid mode: with DVB-S2, 9/10 needs normal frames.";
	char b[200];
	const double occupied = obs_data_get_int(s, S_SR) * (1 + r.rolloff_pct / 100.0);
	snprintf(b, sizeof(b), "Channel %.1f kbit/s, video %d kbit/s, audio %d kbit/s, about %.0f kHz wide",
		 r.channel / 1e3, r.video / 1000, r.audio / 1000, occupied);
	return b;
}

static void fill_encoders(obs_property_t *list, bool h264)
{
	obs_property_list_clear(list);
	obs_property_list_add_string(list, "Automatic", "auto");
	for (auto &c : available_video_codecs(h264))
		obs_property_list_add_string(list, c.label, c.name);
}

static bool on_format(obs_properties_t *p, obs_property_t *, obs_data_t *s)
{
	const bool h264 = !strcmp(obs_data_get_string(s, S_FORMAT), "h264");
	const std::string chosen = obs_data_get_string(s, S_CODEC);
	fill_encoders(obs_properties_get(p, S_CODEC), h264);
	bool found = chosen == "auto";
	for (auto &c : available_video_codecs(h264))
		found |= chosen == c.name;
	if (!found)
		obs_data_set_string(s, S_CODEC, "auto");
	return true;
}

static std::string freq_text(obs_data_t *s)
{
	FreqPlan f = plan_frequency(s);
	if (!f.error.empty())
		return f.error;
	char b[200];
	if (f.converted)
		snprintf(b, sizeof(b), "Pluto output: %.6f MHz\nOn air: %.6f MHz", f.pluto, f.air);
	else
		snprintf(b, sizeof(b), "Pluto output and on air: %.6f MHz", f.air);
	return b;
}

static bool on_change(obs_properties_t *p, obs_property_t *, obs_data_t *s)
{
	const std::string mode = obs_data_get_string(s, S_MODE);
	const bool pluto = mode == "pluto", udp = mode == "udp";
	auto show = [&](const char *n, bool v) { obs_property_set_visible(obs_properties_get(p, n), v); };

	const double ch = obs_data_get_double(s, S_CHANNEL);
	for (const char *n : {S_URI, S_CHANNEL, S_UPCONV, S_GAIN, S_PTT, "frequencies"})
		show(n, pluto);
	show(S_FREQ, pluto && ch <= 0);
	show(S_LO, pluto && strcmp(obs_data_get_string(s, S_UPCONV), "none") != 0);
	obs_property_set_description(obs_properties_get(p, "frequencies"), freq_text(s).c_str());
	for (const char *n : {S_HOST, S_PORT, S_UDPPCT, "udp_note"})
		show(n, udp);
	show(S_FILE, mode == "tsfile" || mode == "iqfile");
	show(S_STEREO, obs_data_get_int(s, S_ARATE) >= 24);
	const bool s2 = strcmp(obs_data_get_string(s, S_STANDARD), "DVB-S") != 0;
	for (const char *n : {S_MODULATION, S_ROLLOFF, S_PILOTS, S_FRAME})
		show(n, s2);
	show("dvbs_note", !s2);
	show(S_VRATE, !obs_data_get_bool(s, S_VAUTO));
	obs_property_set_description(obs_properties_get(p, "rates"), rate_text(s).c_str());
	return true;
}

static void fill_fec(obs_property_t *list, const std::vector<FecOption> &options)
{
	obs_property_list_clear(list);
	for (auto &f : options)
		obs_property_list_add_string(list, f.name, f.name);
}

/* Standard or modulation changed: each has its own code rates */
static bool on_modulation(obs_properties_t *p, obs_property_t *o, obs_data_t *s)
{
	const auto options = fec_options(obs_data_get_string(s, S_STANDARD), obs_data_get_string(s, S_MODULATION));
	const std::string fec = obs_data_get_string(s, S_FEC), use = closest_fec(options, fec);
	fill_fec(obs_properties_get(p, S_FEC), options);
	if (!use.empty() && use != fec)
		obs_data_set_string(s, S_FEC, use.c_str());
	return on_change(p, o, s);
}

static const char *toggle_label()
{
	return output && output_running(output) ? "STOP TRANSMITTING" : "Start transmitting";
}

/* Button handlers must not rebuild the window themselves (that would delete
 * the button being clicked). Returning true makes OBS redraw it afterwards. */
static bool show_status(obs_properties_t *p)
{
	if (output)
		obs_property_set_description(obs_properties_get(p, "status"), status_text().c_str());
	obs_property_set_description(obs_properties_get(p, "toggle"), toggle_label());
	return true;
}

static obs_properties_t *control_properties(void *)
{
	obs_properties_t *p = obs_properties_create();
	obs_property_t *o;
	const bool active = output && output_running(output);

	obs_properties_add_text(p, "status", status_text().c_str(), OBS_TEXT_INFO);
	obs_properties_add_button2(
		p, "toggle", toggle_label(),
		[](obs_properties_t *props, obs_property_t *, void *) {
			if (output_running(output))
				tx_stop();
			else
				tx_start();
			return show_status(props);
		},
		nullptr);
	obs_properties_add_button2(
		p, "refresh", "Refresh status",
		[](obs_properties_t *props, obs_property_t *, void *) { return show_status(props); }, nullptr);

	/* Station */
	o = obs_properties_add_text(p, S_CALL, "Callsign (service name)", OBS_TEXT_DEFAULT);
	obs_property_set_long_description(o, "Shown by receivers. Up to 40 characters");
	o = obs_properties_add_text(p, S_PROVIDER, "Provider name", OBS_TEXT_DEFAULT);
	obs_property_set_long_description(o, "Shown by receivers next to the callsign. Up to 40 characters, may be empty");
	o = obs_properties_add_list(p, S_MODE, "Send to", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "Pluto, standard firmware (modulated by this plugin)", "pluto");
	obs_property_list_add_string(o, "Pluto, F5OEO DATV firmware (transport stream over UDP)", "udp");
	obs_property_list_add_string(o, "Test: transport stream file", "tsfile");
	obs_property_list_add_string(o, "Test: IQ file (int16)", "iqfile");
	obs_property_set_modified_callback(o, on_change);

	obs_properties_add_text(p, S_URI, "Pluto address (auto, usb:, ip:192.168.2.1)", OBS_TEXT_DEFAULT);
	o = obs_properties_add_list(p, S_CHANNEL, "Channel (MHz)", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_FLOAT);
	for (auto &c : channels)
		obs_property_list_add_float(o, c.label, c.uplink);
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_float(p, S_FREQ, "On-air frequency", 70, 50000, 0.000001);
	obs_property_float_set_suffix(o, " MHz");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_list(p, S_UPCONV, "Up-converter", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "None, the Pluto transmits directly", "none");
	obs_property_list_add_string(o, "LO below the on-air frequency (usual)", "below");
	obs_property_list_add_string(o, "LO above the on-air frequency (inverting)", "above");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_float(p, S_LO, "Up-converter LO", 0, 50000, 0.000001);
	obs_property_float_set_suffix(o, " MHz");
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, "frequencies", "", OBS_TEXT_INFO);
	o = obs_properties_add_float_slider(p, S_GAIN, "Output level (0 = maximum)", -89, 0, 0.5);
	obs_property_float_set_suffix(o, " dB");
	obs_property_set_long_description(o, "Can be changed while transmitting");
	obs_properties_add_bool(p, S_PTT, "Drive GPO0 high while transmitting (PTT)");

	obs_properties_add_text(p, S_HOST, "Pluto IP address", OBS_TEXT_DEFAULT);
	obs_properties_add_int(p, S_PORT, "UDP port", 1, 65535, 1);
	o = obs_properties_add_int(p, S_UDPPCT, "Stream rate, share of the channel", 50, 100, 1);
	obs_property_int_set_suffix(o, " %");
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, "udp_note",
				"Set frequency, power, symbol rate, modulation and PTT on the Pluto's own web page, "
				"and choose the same standard and modulation below.",
				OBS_TEXT_INFO);
	obs_properties_add_path(p, S_FILE, "File", OBS_PATH_FILE_SAVE, nullptr, nullptr);
	o = obs_properties_add_int(p, S_MAXTIME, "Stop automatically after (0 = never)", 0, 600, 1);
	obs_property_int_set_suffix(o, " min");

	/* Modulation */
	o = obs_properties_add_list(p, S_STANDARD, "Standard", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "DVB-S2", "DVB-S2");
	obs_property_list_add_string(o, "DVB-S (older receivers)", "DVB-S");
	obs_property_set_modified_callback(o, on_modulation);
	obs_properties_add_text(p, "dvbs_note", "DVB-S always uses QPSK and roll-off 0.35.", OBS_TEXT_INFO);
	o = obs_properties_add_list(p, S_SR, "Symbol rate", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	for (int sr : {125, 250, 333, 500, 1000, 1500, 2000})
		obs_property_list_add_int(o, (std::to_string(sr) + " kS/s").c_str(), sr);
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_list(p, S_MODULATION, "Modulation", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "QPSK", "QPSK");
	obs_property_list_add_string(o, "8PSK", "8PSK");
	obs_property_set_modified_callback(o, on_modulation);
	o = obs_properties_add_list(p, S_FEC, "FEC", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	fill_fec(o, fec_options("DVB-S2", "QPSK"));
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_list(p, S_ROLLOFF, "Roll-off", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(o, "0.20", 20);
	obs_property_list_add_int(o, "0.25", 25);
	obs_property_list_add_int(o, "0.35", 35);
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_bool(p, S_PILOTS, "Pilots");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_bool(p, S_FRAME, "Short frames (16200)");
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, "rates", "", OBS_TEXT_INFO);

	/* Encoding */
	o = obs_properties_add_list(p, S_FORMAT, "Video format", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "H.265 (better picture at low rates)", "h265");
	obs_property_list_add_string(o, "H.264 (works with more receivers and encoders)", "h264");
	obs_property_set_modified_callback(o, on_format);
	o = obs_properties_add_list(p, S_CODEC, "Encoder", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	fill_encoders(o, false);
	o = obs_properties_add_list(p, S_EFFORT, "Encoder effort", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(o, "Fast", 0);
	obs_property_list_add_int(o, "Balanced", 1);
	obs_property_list_add_int(o, "Best picture", 2);
	o = obs_properties_add_list(p, S_SIZE, "Picture size", OBS_COMBO_TYPE_EDITABLE, OBS_COMBO_FORMAT_STRING);
	for (const char *z : {"640x360", "848x480", "960x540", "1280x720", "1920x1080"})
		obs_property_list_add_string(o, z, z);
	o = obs_properties_add_int(p, S_FPS, "Frames per second", 5, 60, 1);
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_bool(p, S_VAUTO, "Fit video bitrate to the channel");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_int(p, S_VRATE, "Video bitrate", 40, 5000, 5);
	obs_property_int_set_suffix(o, " kbit/s");
	o = obs_properties_add_list(p, S_ARATE, "Audio bitrate (AAC)", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(o, "8 kbit/s (muffled speech)", 8);
	obs_property_list_add_int(o, "12 kbit/s (speech, like SSB)", 12);
	obs_property_list_add_int(o, "16 kbit/s (clear speech)", 16);
	for (int a : {24, 32, 48, 64, 96, 128})
		obs_property_list_add_int(o, (std::to_string(a) + " kbit/s").c_str(), a);
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_bool(p, S_STEREO, "Stereo (24 kbit/s and above)");
	obs_properties_add_int(p, S_TRACK, "OBS audio track", 1, 6, 1);
	o = obs_properties_add_int(p, S_DELAY, "Delay budget", 400, 4000, 100);
	obs_property_int_set_suffix(o, " ms");
	obs_property_set_long_description(o, "A longer delay lets the encoder spend more bits on difficult pictures");

	if (active)
		for (const char *n : {S_CALL, S_PROVIDER, S_MODE, S_URI, S_CHANNEL, S_FREQ, S_UPCONV, S_LO, S_PTT, S_HOST, S_PORT, S_UDPPCT,
				      S_FILE, S_MAXTIME, S_SR, S_STANDARD, S_MODULATION, S_FEC, S_ROLLOFF, S_PILOTS, S_FRAME, S_FORMAT, S_CODEC,
				      S_EFFORT, S_SIZE, S_FPS, S_VAUTO, S_VRATE, S_ARATE, S_STEREO, S_TRACK, S_DELAY})
			obs_property_set_enabled(obs_properties_get(p, n), false);
	return p;
}

static void register_control()
{
	struct obs_source_info i = {};
	i.id = CONTROL_ID;
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_DO_NOT_DUPLICATE;
	i.get_name = [](void *) { return "DATV Tx"; };
	i.create = [](obs_data_t *, obs_source_t *s) -> void * { return s; };
	i.destroy = [](void *) {};
	i.get_defaults = output_defaults;
	i.get_properties = control_properties;
	i.update = [](void *, obs_data_t *s) {
		if (!control)
			return;
		if (output)
			output_set_gain(output, obs_data_get_double(s, S_GAIN));
		save_settings();
	};
	obs_register_source(&i);
}

/* ---- module ----------------------------------------------------------- */

static void shutdown()
{
	closing = true;
	if (output) {
		signal_handler_t *sh = obs_output_get_signal_handler(output);
		signal_handler_disconnect(sh, "start", on_output_signal, nullptr);
		signal_handler_disconnect(sh, "stop", on_output_signal, nullptr);
		output_stop(output);
		obs_output_release(output);
		output = nullptr;
	}
	if (control) {
		save_settings();
		obs_source_t *c = control;
		control = nullptr;
		obs_source_release(c);
	}
	if (hotkeys != OBS_INVALID_HOTKEY_PAIR_ID) {
		obs_hotkey_pair_unregister(hotkeys);
		hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;
	}
}

static void on_frontend_event(enum obs_frontend_event e, void *)
{
	if (e == OBS_FRONTEND_EVENT_EXIT) {
		closing = true;
		controls_button_destroy();
		shutdown();
	}
	if (e == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		if (controls_button_create(on_button)) {
			output_phase_changed = on_phase;
			update_button();
		}
		/* Used by the automated test only */
		if (getenv("DATV_TX_AUTOSTART"))
			tx_start();
		if (getenv("DATV_TX_AUTOOPEN"))
			obs_frontend_open_source_properties(control);
	}
}

static void on_frontend_save(obs_data_t *, bool saving, void *)
{
	if (saving)
		save_settings();
}

MODULE_EXPORT bool obs_module_load(void)
{
	register_datv_output();
	register_control();
	plog(LOG_INFO, "version %s", VERSION);
	return true;
}

MODULE_EXPORT void obs_module_post_load(void)
{
	obs_data_t *s = load_settings();
	hotkeys = obs_hotkey_pair_register_frontend("datv_tx_start", "DATV Tx: start transmitting",
						    "datv_tx_stop", "DATV Tx: stop transmitting", hk_start,
						    hk_stop, nullptr, nullptr);
	obs_data_array_t *a = obs_data_get_array(s, "hotkey_start"), *b = obs_data_get_array(s, "hotkey_stop");
	if (a && b)
		obs_hotkey_pair_load(hotkeys, a, b);
	obs_data_array_release(a);
	obs_data_array_release(b);
	obs_data_erase(s, "hotkey_start");
	obs_data_erase(s, "hotkey_stop");

	control = obs_source_create_private(CONTROL_ID, "DATV Tx", s);
	output = obs_output_create(DATV_OUTPUT_ID, "DATV Tx", s, nullptr);
	obs_data_release(s);
	if (output) {
		signal_handler_t *sh = obs_output_get_signal_handler(output);
		signal_handler_connect(sh, "start", on_output_signal, nullptr);
		signal_handler_connect(sh, "stop", on_output_signal, nullptr);
	}
	obs_frontend_add_tools_menu_item(
		"DATV Tx", [](void *) { obs_frontend_open_source_properties(control); }, nullptr);
	if (obs_get_module(OLD_MODULE))
		plog(LOG_WARNING, "The old version (" OLD_MODULE ") is also installed. Delete its folder.");
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	obs_frontend_add_save_callback(on_frontend_save, nullptr);
}

MODULE_EXPORT void obs_module_unload(void)
{
	shutdown();
}
