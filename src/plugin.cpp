/*
 * Module entry, control window and hotkeys.
 *
 * The window is OBS's own properties dialog, opened on a hidden private
 * source. That avoids a Qt dependency, so one binary works whatever Qt
 * version OBS uses.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "channels.h"
#include "controls_button.h"
#include "dvbs.h"
#include "encoder.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "f5oeo.h"
#include "output.h"
#include "radio.h"
#include "status_label.h"
#include <obs-frontend-api.h>
#include <util/platform.h>

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_name(void)
{
	return "DATV Tx";
}
MODULE_EXPORT const char *obs_module_description(void)
{
	return "DVB-S and DVB-S2 amateur television transmitter for the ADALM-Pluto, HackRF One, LimeSDR Mini and Muntjac";
}

#define CONTROL_ID "datv_tx_control"

/* One hidden source per profile in use: its settings, and the file they belong
 * to. A window that is still open for the previous profile keeps writing to its
 * own file and never to that of the new profile. */
struct Control {
	obs_source_t *source;
	std::string file; /* empty if OBS gives no profile folder */
};

/* Protects control, Control::file and the profile names. Never hold it while
 * calling something that can open or close a window. */
static std::mutex control_lock;
static obs_source_t *control = nullptr;
static std::string profile_file, previous_file, profile_name; /* the profile chosen in OBS */
static obs_output_t *output = nullptr;
static obs_hotkey_pair_id hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;

/* ---- start / stop ----------------------------------------------------- */

/* A new reference to the current control, or null */
static obs_source_t *get_control()
{
	std::lock_guard<std::mutex> g(control_lock);
	return control ? obs_source_get_ref(control) : nullptr;
}

static void refresh_window()
{
	if (obs_source_t *c = get_control()) {
		obs_source_update_properties(c);
		obs_source_release(c);
	}
}

static void open_window()
{
	if (obs_source_t *c = get_control()) {
		obs_frontend_open_source_properties(c);
		obs_source_release(c);
	}
}

static obs_source_t *use_profile();
static void retire(obs_source_t *old);

static bool tx_start()
{
	obs_source_t *old;
	{
		std::lock_guard<std::mutex> g(control_lock);
		if (!output || !control || output_running(output))
			return true;
		old = use_profile();
		obs_data_t *s = obs_source_get_settings(control), *o = obs_output_get_settings(output);
		/* An update only adds values. Without clearing, a value from another
		 * profile would stay where this one has the default. */
		obs_data_clear(o);
		obs_output_update(output, s);
		obs_data_release(o);
		obs_data_release(s);
	}
	retire(old);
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
	if (!closing)
		open_window();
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

static void follow_profile();

static void on_phase(bool failed)
{
	if (closing)
		return;
	obs_queue_task(
		OBS_TASK_UI,
		[](void *p) {
			if (closing)
				return;
			follow_profile();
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

/* ---- settings files --------------------------------------------------- */

/* Each OBS profile has its own settings, in this file in the profile's folder.
 * OBS copies it when a profile is duplicated or renamed. The module's own
 * settings.json has the hotkeys, and the last used settings for a profile that
 * has none yet. */
#define PROFILE_FILE "datv-tx.json"

/* Call with control_lock held */
static void save_profile(Control *c)
{
	if (c->file.empty())
		return;
	obs_data_t *s = obs_source_get_settings(c->source), *file = obs_data_create();
	obs_data_apply(file, s);
	obs_data_erase(file, S_CHANNEL_TEXT);
	obs_data_save_json_safe(file, c->file.c_str(), "tmp", "bak");
	obs_data_release(file);
	obs_data_release(s);
}

/* Call without control_lock: OBS runs hotkeys with its hotkey lock held, and
 * they take control_lock, so the hotkeys must be read first. */
static void save_settings()
{
	obs_data_array_t *a = nullptr, *b = nullptr;
	obs_hotkey_pair_save(hotkeys, &a, &b);
	std::lock_guard<std::mutex> g(control_lock);
	if (!control) {
		obs_data_array_release(a);
		obs_data_array_release(b);
		return;
	}
	save_profile((Control *)obs_obj_get_data(control));
	char *dir = obs_module_config_path("");
	char *path = obs_module_config_path("settings.json");
	if (dir && path) {
		os_mkdirs(dir);
		obs_data_t *s = obs_source_get_settings(control);
		obs_data_t *file = obs_data_create();
		obs_data_apply(file, s);
		obs_data_erase(file, S_CHANNEL_TEXT);
		if (a)
			obs_data_set_array(file, "hotkey_start", a);
		if (b)
			obs_data_set_array(file, "hotkey_stop", b);
		obs_data_save_json_safe(file, path, "tmp", "bak");
		obs_data_release(file);
		obs_data_release(s);
	}
	obs_data_array_release(a);
	obs_data_array_release(b);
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

/* ---- OBS profiles ------------------------------------------------------ */

/* Ask OBS which profile is chosen. UI thread only */
static void read_profile()
{
	char *dir = obs_frontend_get_current_profile_path(), *name = obs_frontend_get_current_profile();
	std::lock_guard<std::mutex> g(control_lock);
	previous_file = profile_file;
	profile_file = dir && *dir ? std::string(dir) + "/" PROFILE_FILE : "";
	profile_name = name ? name : "";
	bfree(dir);
	bfree(name);
}

/* Makes the settings of the chosen profile current. A profile without settings
 * gets a copy of "fallback". Returns the previous control, for retire().
 * Call with control_lock held and only while off the air. */
static obs_source_t *load_profile(obs_data_t *fallback)
{
	obs_data_t *s = profile_file.empty() ? nullptr : obs_data_create_from_json_file_safe(profile_file.c_str(), "bak");
	const bool own = s != nullptr;
	if (own) {
		split_modcod(s);
	} else {
		s = obs_data_create();
		obs_data_apply(s, fallback);
	}
	obs_source_t *old = control;
	control = obs_source_create_private(CONTROL_ID, "DATV Tx", s);
	((Control *)obs_obj_get_data(control))->file = profile_file;
	plog(LOG_INFO, "Profile '%s': %s, %s %d kS/s, %.6f MHz, %.1f dB", profile_name.c_str(),
	     own ? "own settings" : "no settings yet, copied the current ones", obs_data_get_string(s, S_STANDARD),
	     (int)obs_data_get_int(s, S_SR), plan_frequency(s).air, obs_data_get_double(s, S_GAIN));
	obs_data_release(s);
	save_profile((Control *)obs_obj_get_data(control));
	return old;
}

/* Call with control_lock held. Does nothing if the profile is in use already */
static obs_source_t *use_profile()
{
	if (!control || ((Control *)obs_obj_get_data(control))->file == profile_file)
		return nullptr;
	obs_data_t *s = obs_source_get_settings(control);
	obs_source_t *old = load_profile(s);
	obs_data_release(s);
	return old;
}

/* Closes a window that still shows the previous profile */
static void retire(obs_source_t *old)
{
	if (!old)
		return;
	obs_source_remove(old);
	obs_source_release(old);
}

/* While transmitting, the settings on the air stay. This is called again when
 * the transmission has ended, and tx_start() makes sure of it. */
static void follow_profile()
{
	obs_source_t *old = nullptr;
	{
		std::lock_guard<std::mutex> g(control_lock);
		if (output && !output_running(output))
			old = use_profile();
	}
	if (old)
		save_settings();
	retire(old);
}

static bool is_current(void *data)
{
	std::lock_guard<std::mutex> g(control_lock);
	return control && obs_obj_get_data(control) == data;
}

static obs_data_t *control_settings()
{
	std::lock_guard<std::mutex> g(control_lock);
	return obs_source_get_settings(control);
}

static std::string status_text()
{
	std::string s = output ? output_status(output) : "";
	{
		std::lock_guard<std::mutex> g(control_lock);
		if (control && ((Control *)obs_obj_get_data(control))->file != profile_file)
			s += "\nThe settings of profile \"" + profile_name + "\" will be used after this transmission.";
		else if (!profile_name.empty())
			s += "\nProfile: " + profile_name;
	}
	if (obs_get_module(OLD_MODULE))
		s += "\nThe old version (" OLD_MODULE ") is still installed. Close OBS and delete its folder.";
	return s;
}

/* ---- the control window ----------------------------------------------- */

static ChannelList channel_list; /* UI thread only */

/* Read each time a window is made, so that a file edited by hand needs no restart */
static void load_channels()
{
	static std::string logged;
	std::string text, err;
	const bool ok = read_channels(text, err);
	channel_list = parse_channels(text);
	if (!ok)
		channel_list.problems = err;
	if (channel_list.problems != logged && !channel_list.problems.empty())
		plog(LOG_WARNING, "Channel list %s: %s", channels_path().c_str(), channel_list.problems.c_str());
	logged = channel_list.problems;
}

/* The chosen frequency stays when it is not in the list (any more). Without an entry for it
 * OBS would show the first channel and later use it. */
static void fill_channels(obs_property_t *list, double chosen)
{
	bool found = chosen <= 0;
	obs_property_list_clear(list);
	for (auto &c : channel_list.channels) {
		obs_property_list_add_float(list, c.label.c_str(), c.freq);
		found |= c.freq == chosen;
	}
	if (!found)
		obs_property_list_add_float(list, (mhz_text(chosen) + " MHz (not in the list)").c_str(), chosen);
	obs_property_list_add_float(list, "Other frequency", 0);
}

static std::string rate_text(obs_data_t *s)
{
	RatePlan r = plan_rates(s);
	if (!r.valid)
		return "Not a valid mode: with DVB-S2, 9/10 needs normal frames.";
	char b[200];
	if (!strcmp(obs_data_get_string(s, S_MODE), "stream")) {
		int n = 0;
		if (r.channel > 0)
			n = snprintf(b, sizeof(b), "Channel %.1f kbit/s, ", r.channel / 1e3);
		snprintf(b + n, sizeof(b) - n, "%s %.1f kbit/s, video %d kbit/s, audio %d kbit/s", n ? "stream" : "Stream",
			 r.mux / 1e3, r.video / 1000, r.audio / 1000);
		return b;
	}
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
	const RadioInfo *radio = radio_info(obs_data_get_string(s, S_MODE));
	const char *name = radio ? radio->name : "Radio";
	if (f.converted)
		snprintf(b, sizeof(b), "%s output: %.6f MHz\nOn air: %.6f MHz", name, f.radio, f.air);
	else
		snprintf(b, sizeof(b), "%s output and on air: %.6f MHz", name, f.air);
	return b;
}

static void fill_fec(obs_property_t *list, const std::vector<FecOption> &options)
{
	obs_property_list_clear(list);
	for (auto &f : options)
		obs_property_list_add_string(list, f.name, f.name);
}

static void update_fec(obs_properties_t *p, obs_data_t *s)
{
	const auto options = fec_options(obs_data_get_string(s, S_STANDARD), obs_data_get_string(s, S_MODULATION));
	const std::string fec = obs_data_get_string(s, S_FEC), use = closest_fec(options, fec);
	fill_fec(obs_properties_get(p, S_FEC), options);
	if (!use.empty() && use != fec)
		obs_data_set_string(s, S_FEC, use.c_str());
}

/* Greys out what the radio cannot transmit. If that was chosen, for another radio, it
 * becomes DVB-S2 and the nearest lower symbol rate. */
static void limit_choices(obs_properties_t *p, obs_data_t *s)
{
	obs_data_t *t = obs_data_create(); /* to ask about one choice at a time */
	obs_data_set_string(t, S_MODE, obs_data_get_string(s, S_MODE));
	auto reset = [&] {
		obs_data_set_string(t, S_STANDARD, obs_data_get_string(s, S_STANDARD));
		obs_data_set_string(t, S_MODULATION, obs_data_get_string(s, S_MODULATION));
		obs_data_set_int(t, S_SR, obs_data_get_int(s, S_SR));
	};
	auto each = [&](const char *name, auto choose) {
		obs_property_t *list = obs_properties_get(p, name);
		for (size_t i = 0; i < obs_property_list_item_count(list); i++) {
			choose(list, i);
			obs_property_list_item_disable(list, i, !radio_limit(t).empty());
		}
		reset();
	};

	obs_data_set_string(t, S_MODULATION, "QPSK");
	obs_data_set_int(t, S_SR, 333); /* so that only the standard counts */
	each(S_STANDARD, [&](obs_property_t *l, size_t i) { obs_data_set_string(t, S_STANDARD, obs_property_list_item_string(l, i)); });
	obs_data_set_string(t, S_MODULATION, "QPSK");
	obs_data_set_int(t, S_SR, 333);
	if (!radio_limit(t).empty()) {
		obs_data_set_string(s, S_STANDARD, "DVB-S2");
		update_fec(p, s);
	}
	reset();

	long long best = 0;
	each(S_SR, [&](obs_property_t *l, size_t i) {
		const long long sr = obs_property_list_item_int(l, i);
		obs_data_set_int(t, S_SR, sr);
		if (sr <= obs_data_get_int(s, S_SR) && radio_limit(t).empty())
			best = sr;
	});
	if (!radio_limit(t).empty() && best)
		obs_data_set_int(s, S_SR, best);
	reset();
	each(S_MODULATION, [&](obs_property_t *l, size_t i) { obs_data_set_string(t, S_MODULATION, obs_property_list_item_string(l, i)); });
	obs_data_release(t);
}

static bool on_change(obs_properties_t *p, obs_property_t *, obs_data_t *s)
{
	limit_choices(p, s);
	const std::string mode = obs_data_get_string(s, S_MODE);
	const bool pluto = mode == "pluto", udp = mode == "udp", hackrf = mode == "hackrf", lime = mode == "lime",
		   muntjac = mode == "muntjac", stream = mode == "stream";
	const RadioInfo *radio = radio_info(mode);
	auto show = [&](const char *n, bool v) { obs_property_set_visible(obs_properties_get(p, n), v); };

	const double ch = obs_data_get_double(s, S_CHANNEL);
	for (const char *n : {S_CHANNEL, S_UPCONV, S_GAIN, "frequencies"})
		show(n, radio);
	fill_channels(obs_properties_get(p, S_CHANNEL), ch);
	obs_property_set_description(obs_properties_get(p, S_CHANNEL), channel_list.title.c_str());
	/* The text exists only while it is edited, so an unfinished edit survives a rebuilt window */
	const bool editing = obs_data_has_user_value(s, S_CHANNEL_TEXT);
	show("channels_edit", radio && !editing);
	for (const char *n : {S_CHANNEL_TEXT, "channels_note", "channels_save", "channels_cancel"})
		show(n, radio && editing);
	show("channels_problem", radio && !editing && !channel_list.problems.empty());
	obs_property_set_description(obs_properties_get(p, "channels_problem"),
				     ("Left out of the channel list:\n" + channel_list.problems).c_str());
	show(S_URI, pluto);
	show(S_PTT, pluto || lime);
	obs_property_set_description(obs_properties_get(p, S_PTT), lime ? "Drive GPIO0 high while transmitting (PTT)" : "Drive GPO0 high while transmitting (PTT)");
	for (const char *n : {S_HACKRF_SERIAL, S_HACKRF_AMP, "hackrf_note"})
		show(n, hackrf);
	for (const char *n : {S_LIME_SERIAL, "lime_note"})
		show(n, lime);
	for (const char *n : {S_MUNTJAC_PORT, "muntjac_note"})
		show(n, muntjac);
	if (radio) {
		/* Below its range a radio would send more than was asked for */
		obs_property_float_set_limits(obs_properties_get(p, S_GAIN), radio->min_db, 0, radio->step_db);
		if (obs_data_get_double(s, S_GAIN) < radio->min_db)
			obs_data_set_double(s, S_GAIN, radio->min_db);
	}
	show(S_PROVIDER, !udp);
	show(S_FREQ, radio && ch <= 0);
	show(S_LO, radio && strcmp(obs_data_get_string(s, S_UPCONV), "none") != 0);
	obs_property_set_description(obs_properties_get(p, "frequencies"), freq_text(s).c_str());
	for (const char *n : {S_HOST, S_PORT, "store_call", "udp_note"})
		show(n, udp);
	for (const char *n : {S_STREAM_HOST, S_STREAM_PORT, S_STREAM_AUTO, "stream_note"})
		show(n, stream);
	const bool by_hand = stream_rate_by_hand(s); /* then the modulation does not matter */
	show(S_STREAM_RATE, by_hand);
	for (const char *n : {S_STANDARD, S_SR, S_FEC})
		show(n, !by_hand);
	show(S_FILE, mode == "tsfile" || mode == "iqfile");
	show(S_STEREO, obs_data_get_int(s, S_ARATE) >= 24);
	const bool s2 = strcmp(obs_data_get_string(s, S_STANDARD), "DVB-S") != 0;
	for (const char *n : {S_MODULATION, S_PILOTS, S_FRAME})
		show(n, s2 && !by_hand);
	show(S_ROLLOFF, s2 && !udp && !stream && !muntjac); /* the F5OEO firmware always uses 0.20, the Muntjac 0.35 */
	show("dvbs_note", !s2 && !by_hand);
	std::string note = "Experimental: needs a Pluto on wired gigabit Ethernet, with its address set as ip:... above. "
			   "Lost samples are not reported, so check the signal on a receiver or spectrum analyser.";
	if (udp || hackrf || lime)
		note = firmware_warning(s);
	if (muntjac)
		note = radio_limit(s);
	show("fast_note", radio && (muntjac || obs_data_get_int(s, S_SR) > 2000) && !note.empty());
	obs_property_set_description(obs_properties_get(p, "fast_note"), note.c_str());
	show(S_VRATE, !obs_data_get_bool(s, S_VAUTO));
	obs_property_set_description(obs_properties_get(p, "rates"), rate_text(s).c_str());
	return true;
}

/* Standard or modulation changed: each has its own code rates */
static bool on_modulation(obs_properties_t *p, obs_property_t *o, obs_data_t *s)
{
	update_fec(p, s);
	return on_change(p, o, s);
}

static const char *toggle_label()
{
	return output && output_running(output) ? "STOP TRANSMITTING" : "Start transmitting";
}

/* The window finds itself by this label, see status_label.cpp. It must be one that is
 * never hidden, and without a long description, which would change its text. */
#define MARKER_LABEL "Audio bitrate (AAC)"
#define STATUS_SECONDS 2.0f

/* A button's answer stays in place of the status for a while */
static uint64_t message_until = 0; /* UI thread only */

static void show_message(obs_properties_t *p, const char *text)
{
	obs_property_set_description(obs_properties_get(p, "status"), text);
	message_until = os_gettime_ns() + 10000000000ULL;
}

/* Keeps the status in an open window up to date. Rebuilding the window for that
 * would interrupt typing and close open lists, so only the text is changed. */
static void update_status(void *)
{
	static std::string last;
	if (closing || !output || os_gettime_ns() < message_until)
		return;
	const std::string now = status_text();
	/* Off the air nothing changes, and an answer may stay until something does */
	if (now == last && !output_running(output))
		return;
	last = now;
	status_label_set(MARKER_LABEL, now.c_str());
}

static void on_tick(void *, float seconds)
{
	static float elapsed = 0;
	if ((elapsed += seconds) < STATUS_SECONDS)
		return;
	elapsed = 0;
	if (!closing)
		obs_queue_task(OBS_TASK_UI, update_status, nullptr, false);
}

/* Button handlers must not rebuild the window themselves (that would delete
 * the button being clicked). Returning true makes OBS redraw it afterwards. */
static bool show_status(obs_properties_t *p)
{
	message_until = 0;
	if (output)
		obs_property_set_description(obs_properties_get(p, "status"), status_text().c_str());
	obs_property_set_description(obs_properties_get(p, "toggle"), toggle_label());
	return true;
}

static std::string channels_help()
{
	return "Each line: the on-air frequency in MHz, a space, and any name. \"Title:\" sets the name of the list. "
	       "OK does not save the list, the button below does. All profiles use the same list.\nFile: " + channels_path();
}

static std::string edit_began_with; /* UI thread only */

/* The buttons of the channel list. They work on the settings of their own window. */
static bool edit_channels(obs_properties_t *p, obs_property_t *, void *d)
{
	std::string text, err;
	if (!read_channels(text, err)) {
		show_message(p, err.c_str());
		return true;
	}
	obs_data_t *s = obs_source_get_settings(((Control *)d)->source);
	obs_data_set_string(s, S_CHANNEL_TEXT, text.c_str());
	edit_began_with = text;
	obs_property_set_description(obs_properties_get(p, "channels_note"), channels_help().c_str());
	on_change(p, nullptr, s);
	obs_data_release(s);
	return true;
}

static bool save_channels(obs_properties_t *p, obs_property_t *, void *d)
{
	obs_data_t *s = obs_source_get_settings(((Control *)d)->source);
	const std::string text = obs_data_get_string(s, S_CHANNEL_TEXT);
	std::string err = parse_channels(text).problems;
	if (!err.empty())
		err = "The channel list was not saved.\n" + err;
	if (err.empty() && write_channels(text, err)) {
		load_channels();
		obs_data_erase(s, S_CHANNEL_TEXT);
		on_change(p, nullptr, s);
		show_message(p, "The channel list was saved.");
	} else {
		show_message(p, err.c_str());
		/* The status may be out of sight */
		obs_property_set_description(obs_properties_get(p, "channels_note"), err.c_str());
	}
	obs_data_release(s);
	return true;
}

static bool cancel_channels(obs_properties_t *p, obs_property_t *, void *d)
{
	obs_data_t *s = obs_source_get_settings(((Control *)d)->source);
	obs_data_erase(s, S_CHANNEL_TEXT);
	on_change(p, nullptr, s);
	obs_data_release(s);
	return true;
}

static obs_properties_t *control_properties(void *data)
{
	obs_properties_t *p = obs_properties_create();
	obs_property_t *o;
	const bool active = output && output_running(output);

	message_until = 0;
	obs_properties_add_text(p, "status", status_text().c_str(), OBS_TEXT_INFO);
	obs_properties_add_button2(
		p, "toggle", toggle_label(),
		[](obs_properties_t *props, obs_property_t *, void *d) {
			if (output_running(output)) {
				tx_stop();
			} else if (!is_current(d)) {
				/* What it shows is not what would be transmitted */
				show_message(props, "This window belongs to another profile. Close it and open it again.");
				return true;
			} else {
				tx_start();
			}
			return show_status(props);
		},
		data);

	/* Station */
	o = obs_properties_add_text(p, S_CALL, "Callsign (service name)", OBS_TEXT_DEFAULT);
	obs_property_set_long_description(o, "Shown by receivers. Up to 40 characters");
	/* In place of the provider name, which the F5OEO firmware does not let us set */
	o = obs_properties_add_button2(
		p, "store_call", "Store callsign in the Pluto (it restarts)",
		[](obs_properties_t *props, obs_property_t *, void *d) {
			std::string text = "Not while transmitting.";
			if (!is_current(d)) {
				text = "This window belongs to another profile. Close it and open it again.";
			} else if (!output_running(output)) {
				obs_data_t *s = control_settings();
				text = F5oeoTx::store_callsign(obs_data_get_string(s, S_HOST), obs_data_get_string(s, S_CALL));
				obs_data_release(s);
			}
			show_message(props, text.c_str());
			return true;
		},
		data);
	obs_property_set_long_description(o, "Needed once. This firmware sends the callsign stored in the Pluto");
	o = obs_properties_add_text(p, S_PROVIDER, "Provider name", OBS_TEXT_DEFAULT);
	obs_property_set_long_description(o, "Shown by receivers next to the callsign. Up to 40 characters, may be empty");
	o = obs_properties_add_list(p, S_MODE, "Send to", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "Pluto, standard firmware (modulated by this plugin)", "pluto");
	/* Not the old F5OEO firmware versions, which only take RTMP */
	obs_property_list_add_string(o, "Pluto, F5OEO PlutoDVB2 firmware (controlled by this plugin)", "udp");
	obs_property_list_add_string(o, "HackRF One (modulated by this plugin)", "hackrf");
	obs_property_list_add_string(o, "LimeSDR Mini (modulated by this plugin)", "lime");
	obs_property_list_add_string(o, "Muntjac (not tested on a real one)", "muntjac");
	obs_property_list_add_string(o, "UDP stream to another device (which modulates it)", "stream");
	obs_property_list_add_string(o, "Test: transport stream file", "tsfile");
	obs_property_list_add_string(o, "Test: IQ file (int16)", "iqfile");
	obs_property_set_modified_callback(o, on_change);

	/* Where to send, directly below "Send to" for both firmwares */
	obs_properties_add_text(p, S_URI, "Pluto address (auto, usb:, ip:192.168.2.1)", OBS_TEXT_DEFAULT);
	obs_properties_add_text(p, S_HOST, "Pluto IP address", OBS_TEXT_DEFAULT);
	obs_properties_add_int(p, S_PORT, "UDP port", 1, 65535, 1);
	obs_properties_add_text(p, S_STREAM_HOST, "IP address of the device", OBS_TEXT_DEFAULT);
	obs_properties_add_int(p, S_STREAM_PORT, "Port of the device", 1, 65535, 1);
	obs_properties_add_text(p, "stream_note",
				"The plugin only sends the stream. Set frequency, level, modulation and PTT on the device itself. "
				"UDP gives no answer, so the plugin cannot tell whether the device receives it.",
				OBS_TEXT_INFO);
	o = obs_properties_add_bool(p, S_STREAM_AUTO, "Calculate the stream bitrate from the modulation");
	obs_property_set_long_description(o, "Choose the same modulation below as on the device. The stream uses 90 % of its channel");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_int(p, S_STREAM_RATE, "Stream bitrate", 100, 20000, 1);
	obs_property_int_set_suffix(o, " kbit/s");
	obs_property_set_long_description(o, "The whole transport stream, sent at a constant rate. A little less than the device's channel carries");
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, S_HACKRF_SERIAL, "HackRF serial number (empty: the first one)", OBS_TEXT_DEFAULT);
	obs_properties_add_text(p, S_LIME_SERIAL, "LimeSDR Mini serial number (empty: the first one)", OBS_TEXT_DEFAULT);
	o = obs_properties_add_text(p, S_MUNTJAC_PORT, "Muntjac serial number or port (empty: the first one)", OBS_TEXT_DEFAULT);
	obs_property_set_long_description(o, "For example E46214B063533828, COM5 or /dev/ttyACM0");
	load_channels();
	/* An editor left open without a change would hide, and could undo, later changes to the file */
	obs_data_t *s = data ? obs_source_get_settings(((Control *)data)->source) : nullptr;
	if (s && edit_began_with == obs_data_get_string(s, S_CHANNEL_TEXT))
		obs_data_erase(s, S_CHANNEL_TEXT);
	obs_data_release(s);
	o = obs_properties_add_list(p, S_CHANNEL, "", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_FLOAT); /* filled by on_change() */
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, "channels_problem", "", OBS_TEXT_INFO);
	obs_properties_add_button2(p, "channels_edit", "Edit channel list", edit_channels, data);
	obs_properties_add_text(p, S_CHANNEL_TEXT, "Channel list", OBS_TEXT_MULTILINE);
	obs_properties_add_text(p, "channels_note", channels_help().c_str(), OBS_TEXT_INFO);
	obs_properties_add_button2(p, "channels_save", "Save channel list", save_channels, data);
	obs_properties_add_button2(p, "channels_cancel", "Discard changes to the channel list", cancel_channels, data);
	o = obs_properties_add_float(p, S_FREQ, "On-air frequency", 1, 50000, 0.000001);
	obs_property_float_set_suffix(o, " MHz");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_list(p, S_UPCONV, "Up-converter", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "None, the radio transmits directly", "none");
	obs_property_list_add_string(o, "LO below the on-air frequency (usual)", "below");
	obs_property_list_add_string(o, "LO above the on-air frequency (inverting)", "above");
	obs_property_set_modified_callback(o, on_change);
	o = obs_properties_add_float(p, S_LO, "Up-converter LO", 0, 50000, 0.000001);
	obs_property_float_set_suffix(o, " MHz");
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, "frequencies", "", OBS_TEXT_INFO);
	o = obs_properties_add_float_slider(p, S_GAIN, "Output level (0 = maximum)", -89, 0, 0.5);
	obs_property_float_set_suffix(o, " dB");
	obs_property_set_long_description(o, "Can be changed while transmitting. More power follows after a second, less at once");
	o = obs_properties_add_bool(p, S_HACKRF_AMP, "Use the HackRF's RF amplifier (about 11 dB more)");
	obs_property_set_long_description(o, "Its output level is not adjustable by itself. Try without it first");
	obs_properties_add_text(p, "hackrf_note", "The HackRF has no PTT output. Its level changes in steps of 1 dB.", OBS_TEXT_INFO);
	obs_properties_add_text(p, "lime_note", "Starting takes about 5 seconds, because the LimeSDR Mini calibrates itself. Below -10 dB its level changes in steps of 2 dB. "
				"Above 3 GHz its signal is not clean: use QPSK with FEC 1/2 to 2/3.",
				OBS_TEXT_INFO);
	obs_properties_add_text(p, "muntjac_note", "The Muntjac has no PTT output. It transmits on 389.5 to 510, 779 to 1020 and 2400 to 2483.5 MHz, always with roll-off 0.35. "
				"Its level changes in steps of 1 dB. 8PSK works up to 500 kS/s. Below 1100 MHz it needs a band-pass filter.",
				OBS_TEXT_INFO);
	obs_properties_add_bool(p, S_PTT, "Drive GPO0 high while transmitting (PTT)");

	obs_properties_add_text(p, "udp_note",
				"The plugin sets everything in the Pluto when it starts. The firmware sends the callsign stored "
				"in the Pluto and its own provider name. PTT on GPO0 always follows the transmitter.",
				OBS_TEXT_INFO);
	obs_properties_add_path(p, S_FILE, "File", OBS_PATH_FILE_SAVE, nullptr, nullptr);

	/* Modulation */
	o = obs_properties_add_list(p, S_STANDARD, "Standard", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(o, "DVB-S2", "DVB-S2");
	obs_property_list_add_string(o, "DVB-S (older receivers)", "DVB-S");
	obs_property_set_modified_callback(o, on_modulation);
	obs_properties_add_text(p, "dvbs_note", "DVB-S always uses QPSK and roll-off 0.35.", OBS_TEXT_INFO);
	o = obs_properties_add_list(p, S_SR, "Symbol rate", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	for (int sr : {125, 250, 333, 500, 1000, 1500, 2000, 4000})
		obs_property_list_add_int(o, (std::to_string(sr) + " kS/s").c_str(), sr);
	obs_property_set_modified_callback(o, on_change);
	obs_properties_add_text(p, "fast_note", "", OBS_TEXT_INFO);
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
	o = obs_properties_add_int(p, S_VRATE, "Video bitrate", 40, 10000, 5);
	obs_property_int_set_suffix(o, " kbit/s");
	o = obs_properties_add_list(p, S_ARATE, MARKER_LABEL, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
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
		for (const char *n : {S_CALL, S_PROVIDER, S_MODE, S_URI, S_HACKRF_SERIAL, S_HACKRF_AMP, S_LIME_SERIAL, S_MUNTJAC_PORT, S_CHANNEL, S_CHANNEL_TEXT, "channels_edit", "channels_save", "channels_cancel", S_FREQ, S_UPCONV, S_LO, S_PTT, S_HOST, S_PORT, "store_call",
				      S_STREAM_HOST, S_STREAM_PORT, S_STREAM_AUTO, S_STREAM_RATE,
				      S_FILE, S_SR, S_STANDARD, S_MODULATION, S_FEC, S_ROLLOFF, S_PILOTS, S_FRAME, S_FORMAT, S_CODEC,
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
	i.create = [](obs_data_t *, obs_source_t *s) -> void * { return new Control{s, {}}; };
	i.destroy = [](void *d) { delete (Control *)d; };
	i.get_defaults = output_defaults;
	i.get_properties = control_properties;
	i.update = [](void *d, obs_data_t *s) {
		{
			std::lock_guard<std::mutex> g(control_lock);
			if (!control)
				return;
			if (obs_obj_get_data(control) != d) { /* a window of the previous profile */
				save_profile((Control *)d);
				return;
			}
		}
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
	obs_remove_tick_callback(on_tick, nullptr);
	if (output) {
		signal_handler_t *sh = obs_output_get_signal_handler(output);
		signal_handler_disconnect(sh, "start", on_output_signal, nullptr);
		signal_handler_disconnect(sh, "stop", on_output_signal, nullptr);
		output_stop(output);
		obs_output_release(output);
		output = nullptr;
	}
	obs_source_t *c;
	save_settings();
	{
		std::lock_guard<std::mutex> g(control_lock);
		c = control;
		control = nullptr;
	}
	if (c)
		obs_source_release(c);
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
	if (closing)
		return;
	/* OBS is about to replace its video. Once we are on air it does not. For a
	 * new profile it only reports the change of the list beforehand. */
	if ((e == OBS_FRONTEND_EVENT_PROFILE_CHANGING || e == OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED) && output &&
	    output_phase(output) == Phase::Connecting) {
		plog(LOG_WARNING, "The profile changes: start cancelled");
		tx_stop();
	}
	if (e == OBS_FRONTEND_EVENT_PROFILE_CHANGED) {
		read_profile();
		follow_profile();
		refresh_window();
	}
	if (e == OBS_FRONTEND_EVENT_PROFILE_RENAMED) {
		/* Renamed on the air: same settings, other folder */
		std::lock_guard<std::mutex> g(control_lock);
		Control *c = control ? (Control *)obs_obj_get_data(control) : nullptr;
		if (c && c->file != profile_file && c->file == previous_file) {
			c->file = profile_file;
			save_profile(c);
		}
	}
	if (e == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		output_phase_changed = on_phase;
		if (controls_button_create(on_button, open_window))
			update_button();
		obs_add_tick_callback(on_tick, nullptr);
		/* Used by the automated test only */
		if (getenv("DATV_TX_AUTOSTART"))
			tx_start();
		if (getenv("DATV_TX_AUTOOPEN"))
			open_window();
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

	load_channels(); /* makes the file, so that it can be found */
	read_profile();
	{
		std::lock_guard<std::mutex> g(control_lock);
		load_profile(s);
	}
	output = obs_output_create(DATV_OUTPUT_ID, "DATV Tx", nullptr, nullptr); /* tx_start() gives it the settings */
	obs_data_release(s);
	if (output) {
		signal_handler_t *sh = obs_output_get_signal_handler(output);
		signal_handler_connect(sh, "start", on_output_signal, nullptr);
		signal_handler_connect(sh, "stop", on_output_signal, nullptr);
	}
	obs_frontend_add_tools_menu_item(
		"DATV Tx", [](void *) { open_window(); }, nullptr);
	if (obs_get_module(OLD_MODULE))
		plog(LOG_WARNING, "The old version (" OLD_MODULE ") is also installed. Delete its folder.");
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	obs_frontend_add_save_callback(on_frontend_save, nullptr);
}

MODULE_EXPORT void obs_module_unload(void)
{
	shutdown();
}
