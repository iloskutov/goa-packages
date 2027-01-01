/*
 * \brief  Settings, the built-in app of Fänschterli for the system settings
 * \author Ivan Loskutov
 * \date   2026-12-03
 *
 * A child of the shell's pkg, it runs with the shell. Pages as in
 * Android's Settings: the start page, Network & internet
 * (Wi-Fi and mobile data with their switches), Location (the GNSS
 * switch and what the apps use: the cells or GNSS), Wi-Fi (the switch, the
 * access points, the saved networks), Display (the screen timeout: no touch
 * and no key for that long turn the panel off and lock), Sound (the volume
 * of media and of calls) and About phone. The volume is the shell's: its
 * ROM "volume" has the levels, the report "volume_request" the sliders'.
 * What the other pages show comes from Chacheli's ROM "settings"; a
 * switch or a tap reports a request "settings_request" (the protocol of lf's requests: an id above the
 * highest one answered, an action), whose answer comes in the ROM
 * "settings_answer". A failed request is shown for a few seconds at the
 * bottom, and the pages show the state of "settings" again; after a done
 * one they do so 2 s later, so that a switch never stays where the finger
 * left it if the system did not follow.
 *
 * A protected access point that is not saved asks for the passphrase
 * (the text field takes the keyboard's input); a saved or open one is
 * joined with a tap. A tap on the network in use or a saved one offers to
 * disconnect from or to forget it. The driver scans for access points only
 * while the Wi-Fi page is shown and the app is in front ("wifi_scan_on",
 * "wifi_scan_off").
 *
 * The text is drawn in Liberation Sans from the ROM
 * "LiberationSans-Regular.ttf", at sizes relative to the window's width
 * (1080 pixels on the phone). What the user does is logged (without a
 * passphrase):
 *
 *   settings: wifi_connect Home
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <base/log.h>
#include <libc/component.h>
#include <os/reporter.h>

#include <lvgl_genode.h>

namespace Faenschterli_settings { struct Main; }


struct Faenschterli_settings::Main : Lvgl_genode::Window::Ui
{
	using Ssid  = Genode::String<128>;
	using Value = Genode::String<64>;
	using Text  = Genode::String<160>;
	using Id    = unsigned long;
	using Node  = Genode::Node;

	Genode::Env &_env;

	Genode::Attached_rom_dataspace _ttf;
	Genode::Attached_rom_dataspace _state  { _env, "settings" };
	Genode::Attached_rom_dataspace _answer { _env, "settings_answer" };
	Genode::Attached_rom_dataspace _volume { _env, "volume" };

	Genode::Expanding_reporter _request { _env, "request", "settings_request" };
	Genode::Expanding_reporter _volume_request { _env, "volume", "volume_request" };

	Id _id      = 0;   /* of the last request */
	Id _pending = 0;   /* the request whose answer is awaited, 0 if none */

	/* sizes relative to the phone's width of 1080 pixels */
	int32_t _width = 1080;

	int32_t _px(int32_t phone_px) const { return phone_px*_width/1080; }

	lv_font_t *_font(int32_t px)
	{
		lv_font_t *font = lv_tiny_ttf_create_data(_ttf.local_addr<void>(), _ttf.size(), px);
		font->fallback = (px >= 40) ? &lv_font_montserrat_48 : &lv_font_montserrat_32;
		return font;
	}

	lv_font_t *_title_font = nullptr, *_text_font = nullptr, *_small_font = nullptr;

	static Main &_main(lv_event_t *e) { return *(Main *)lv_event_get_user_data(e); }

	static unsigned _index(lv_event_t *e) {
		return unsigned(uintptr_t(lv_obj_get_user_data(lv_event_get_current_target_obj(e)))); }

	static lv_obj_t *_plain(lv_obj_t *parent)
	{
		lv_obj_t *obj = lv_obj_create(parent);
		lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(obj, 0, 0);
		lv_obj_set_style_radius(obj, 0, 0);
		lv_obj_set_style_pad_all(obj, 0, 0);
		lv_obj_set_style_pad_gap(obj, 0, 0);
		return obj;
	}

	lv_obj_t *_column(lv_obj_t *parent)
	{
		lv_obj_t *obj = _plain(parent);
		lv_obj_set_size(obj, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
		return obj;
	}

	lv_color_t _grey() const { return lv_palette_lighten(LV_PALETTE_GREY, 1); }


	/*
	 * Requests
	 */

	/* the highest id the answers have */
	Id _highest_answered() const
	{
		Node const &answers = _answer.node();
		Id highest = answers.attribute_value("id", Id(0));
		answers.for_each_sub_node("request", [&] (Node const &a) {
			highest = Genode::max(highest, a.attribute_value("id", Id(0))); });
		return highest;
	}

	void _send(char const *action, Ssid const &ssid = Ssid(),
	           char const *passphrase = nullptr, Value const &seconds = Value())
	{
		_id = Genode::max(_id, _highest_answered()) + 1;
		_pending = _id;

		Genode::log("settings: ", action, ssid.valid() ? " " : "", ssid,
		            seconds.valid() ? " " : "", seconds);

		_request.generate([&] (Genode::Generator &g) {
			g.attribute("id",     _id);
			g.attribute("action", action);
			if (ssid.valid())
				g.attribute("ssid", ssid);
			if (seconds.valid())
				g.attribute("seconds", seconds);
			if (passphrase && passphrase[0])
				g.attribute("passphrase", passphrase); });
	}

	void _handle_answer()
	{
		if (_runtime.in_lvgl()) {
			Genode::Signal_transmitter(_answer_handler).submit();
			return;
		}
		_answer.update();

		if (!_pending || !_home)
			return;

		auto check = [&] (Node const &a) {
			if (a.attribute_value("id", Id(0)) != _pending)
				return;
			Value const state = a.attribute_value("state", Value());
			if (state == "running")
				return;
			_pending = 0;
			if (state == "failed") {
				_note(a.attribute_value("message", Text("failed")));
				_update();   /* the switches as they are */
				return;
			}

			/*
			 * Done: the switches show what "settings" says shortly after,
			 * also if it did not change (data that telephony did not
			 * switch)
			 */
			lv_timer_reset(_sync_timer);
			lv_timer_resume(_sync_timer);
		};
		check(_answer.node());
		_answer.node().for_each_sub_node("request", check);
		_runtime.run();
	}

	Genode::Signal_handler<Main> _answer_handler {
		_env.ep(), *this, &Main::_handle_answer };


	/*
	 * Pages
	 */

	lv_obj_t *_screen = nullptr;
	lv_obj_t *_home = nullptr, *_network = nullptr, *_wifi = nullptr,
	         *_saved = nullptr, *_display = nullptr, *_about = nullptr,
	         *_location = nullptr, *_sound = nullptr;

	lv_obj_t *_current = nullptr;

	void _show(lv_obj_t *page)
	{
		lv_obj_t *pages[] = { _home, _network, _wifi, _saved, _display, _about, _location,
		                      _sound };
		for (lv_obj_t *p : pages)
			lv_obj_set_hidden(p, p != page);
		_current = page;
		_update_scan();
	}

	bool _front    = false;   /* the window has the keyboard focus */
	bool _scanning = false;   /* as requested last */

	void _update_scan()
	{
		bool const scan = _front && _current == _wifi;
		if (scan == _scanning)
			return;
		_scanning = scan;
		_send(scan ? "wifi_scan_on" : "wifi_scan_off");
	}

	static void _focus_event(lv_event_t *e)
	{
		_main(e)._front = (lv_event_get_code(e) == LV_EVENT_FOCUSED);
		_main(e)._update_scan();
	}

	static void _go_home   (lv_event_t *e) { _main(e)._show(_main(e)._home); }
	static void _go_network(lv_event_t *e) { _main(e)._show(_main(e)._network); }
	static void _go_wifi   (lv_event_t *e) { _main(e)._show(_main(e)._wifi); }
	static void _go_saved  (lv_event_t *e) { _main(e)._show(_main(e)._saved); }
	static void _go_display(lv_event_t *e) { _main(e)._show(_main(e)._display); }
	static void _go_about  (lv_event_t *e) { _main(e)._show(_main(e)._about); }
	static void _go_location(lv_event_t *e) { _main(e)._show(_main(e)._location); }
	static void _go_sound  (lv_event_t *e) { _main(e)._show(_main(e)._sound); }

	/**
	 * A full-screen page with a title, a back button unless 'back' is
	 * nullptr, and a scrolling column of rows ('content')
	 */
	lv_obj_t *_page(char const *title, lv_event_cb_t back, lv_obj_t *&content)
	{
		lv_obj_t *page = _plain(_screen);
		lv_obj_set_size(page, lv_pct(100), lv_pct(100));
		lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_scrollable(page, false);

		lv_obj_t *header = _plain(page);
		lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_hor(header, _px(24), 0);
		lv_obj_set_style_pad_ver(header, _px(40), 0);
		lv_obj_set_style_pad_column(header, _px(16), 0);
		lv_obj_set_scrollable(header, false);

		if (back) {
			lv_obj_t *button = lv_button_create(header);
			lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
			lv_obj_set_style_shadow_width(button, 0, 0);
			lv_obj_set_style_pad_all(button, _px(24), 0);
			lv_label_set_text(lv_label_create(button), LV_SYMBOL_LEFT);
			lv_obj_add_event_cb(button, back, LV_EVENT_CLICKED, this);
			lv_group_remove_obj(button);
		}

		lv_obj_t *label = lv_label_create(header);
		lv_obj_set_style_text_font(label, _title_font, 0);
		lv_obj_set_flex_grow(label, 1);
		lv_obj_set_style_pad_left(label, back ? 0 : _px(24), 0);
		lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
		lv_label_set_text(label, title);

		content = _plain(page);
		lv_obj_set_width(content, lv_pct(100));
		lv_obj_set_flex_grow(content, 1);
		lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);

		lv_obj_set_hidden(page, true);
		return page;
	}

	struct Row
	{
		lv_obj_t *obj;
		lv_obj_t *icon;
		lv_obj_t *title;
		lv_obj_t *subtitle;
		lv_obj_t *toggle;   /* nullptr without a switch */
	};

	/**
	 * A row of a page: an icon, a title, a subtitle below, a switch
	 */
	Row _row(lv_obj_t *parent, char const *symbol, char const *title,
	         bool with_switch, lv_event_cb_t clicked, void *data = nullptr)
	{
		Row row { };

		row.obj = _plain(parent);
		lv_obj_set_size(row.obj, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(row.obj, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(row.obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_hor(row.obj, _px(48), 0);
		lv_obj_set_style_pad_ver(row.obj, _px(36), 0);
		lv_obj_set_style_pad_column(row.obj, _px(48), 0);
		lv_obj_set_scrollable(row.obj, false);
		lv_obj_set_user_data(row.obj, data);

		/* a tap shows as a lighter background */
		lv_obj_set_style_bg_opa  (row.obj, LV_OPA_20, LV_STATE_PRESSED);
		lv_obj_set_style_bg_color(row.obj, lv_color_white(), LV_STATE_PRESSED);

		lv_obj_set_clickable(row.obj, clicked != nullptr);
		if (clicked)
			lv_obj_add_event_cb(row.obj, clicked, LV_EVENT_CLICKED, this);

		row.icon = lv_label_create(row.obj);
		lv_obj_set_width(row.icon, _px(72));
		lv_obj_set_style_text_align(row.icon, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_text_color(row.icon, lv_palette_lighten(LV_PALETTE_BLUE, 2), 0);
		lv_label_set_text(row.icon, symbol ? symbol : "");

		lv_obj_t *texts = _plain(row.obj);
		lv_obj_set_height(texts, LV_SIZE_CONTENT);
		lv_obj_set_flex_grow(texts, 1);
		lv_obj_set_flex_flow(texts, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_clickable(texts, false);
		lv_obj_set_scrollable(texts, false);

		row.title = lv_label_create(texts);
		lv_obj_set_width(row.title, lv_pct(100));
		lv_label_set_long_mode(row.title, LV_LABEL_LONG_MODE_DOTS);
		lv_label_set_text(row.title, title);

		row.subtitle = lv_label_create(texts);
		lv_obj_set_width(row.subtitle, lv_pct(100));
		lv_obj_set_style_text_font(row.subtitle, _small_font, 0);
		lv_obj_set_style_text_color(row.subtitle, _grey(), 0);
		lv_label_set_long_mode(row.subtitle, LV_LABEL_LONG_MODE_DOTS);
		lv_label_set_text(row.subtitle, "");

		if (with_switch) {
			row.toggle = lv_switch_create(row.obj);
			lv_obj_set_size(row.toggle, _px(150), _px(80));
			lv_group_remove_obj(row.toggle);
		}
		return row;
	}

	void _subtitle(Row const &row, char const *text)
	{
		lv_label_set_text(row.subtitle, text);
		lv_obj_set_hidden(row.subtitle, !text[0]);
	}

	static void _set_switch(Row const &row, bool on, bool enabled)
	{
		if (on) lv_obj_add_state   (row.toggle, LV_STATE_CHECKED);
		else    lv_obj_remove_state(row.toggle, LV_STATE_CHECKED);

		if (enabled) lv_obj_remove_state(row.toggle, LV_STATE_DISABLED);
		else         lv_obj_add_state   (row.toggle, LV_STATE_DISABLED);
	}

	lv_obj_t *_section(lv_obj_t *parent, char const *text)
	{
		lv_obj_t *label = lv_label_create(parent);
		lv_obj_set_width(label, lv_pct(100));
		lv_obj_set_style_pad_hor(label, _px(48), 0);
		lv_obj_set_style_pad_top(label, _px(40), 0);
		lv_obj_set_style_pad_bottom(label, _px(8), 0);
		lv_obj_set_style_text_font(label, _small_font, 0);
		lv_obj_set_style_text_color(label, lv_palette_lighten(LV_PALETTE_BLUE, 2), 0);
		lv_label_set_text(label, text);
		return label;
	}


	/*
	 * The note at the bottom
	 */

	lv_obj_t   *_note_label = nullptr;
	lv_timer_t *_note_timer = nullptr;
	lv_timer_t *_sync_timer = nullptr;   /* re-sync after an answer */

	static void _sync_expired(lv_timer_t *t)
	{
		Main &main = *(Main *)lv_timer_get_user_data(t);
		lv_timer_pause(t);
		main._update();
	}

	void _note(Text const &text)
	{
		lv_label_set_text(_note_label, text.string());
		lv_obj_set_hidden(_note_label, false);
		lv_timer_reset(_note_timer);
		lv_timer_resume(_note_timer);
	}

	static void _note_expired(lv_timer_t *t)
	{
		Main &main = *(Main *)lv_timer_get_user_data(t);
		lv_obj_set_hidden(main._note_label, true);
		lv_timer_pause(t);
	}


	/*
	 * The state of "settings"
	 */

	struct Wifi
	{
		Value driver { };   /* on, off, missing */
		Value state  { };   /* connected, connecting, ..., empty if off */
		Ssid  ssid   { };
		Value ipv4   { };
		bool  auth_failure = false;

		bool in_use() const { return state.valid() && state != "disconnected"; }
	};

	Wifi _wifi_state() const
	{
		Wifi w { };
		_state.node().with_optional_sub_node("wifi", [&] (Node const &wifi) {
			w = { .driver       = wifi.attribute_value("driver", Value()),
			      .state        = wifi.attribute_value("state",  Value()),
			      .ssid         = wifi.attribute_value("ssid",   Ssid()),
			      .ipv4         = wifi.attribute_value("ipv4",   Value()),
			      .auth_failure = wifi.attribute_value("auth_failure", false) }; });
		return w;
	}

	/* what a row of the Wi-Fi says */
	Text _wifi_text(Wifi const &w) const
	{
		if (w.driver == "missing" || !w.driver.valid()) return "Not available";
		if (w.driver != "on")                           return "Off";
		if (w.auth_failure)                             return { w.ssid, ": wrong password" };
		if (w.state == "connected")                     return w.ssid;
		if (w.in_use())                                 return { "Connecting to ", w.ssid };
		return "Not connected";
	}

	bool _mobile(auto const &fn) const
	{
		bool found = false;
		_state.node().with_optional_sub_node("mobile", [&] (Node const &mobile) {
			found = true; fn(mobile); });
		return found;
	}

	Text _mobile_text() const
	{
		Text text { "No telephony" };
		_mobile([&] (Node const &m) {
			Value const status = m.attribute_value("status",     Value());
			Value const oper   = m.attribute_value("operator",   Value());
			Value const tech   = m.attribute_value("technology", Value());
			Value const data   = m.attribute_value("data_state", Value());
			bool  const on     = m.attribute_value("data", Value()) == "on";

			if      (status == "no sim")    text = "No SIM";
			else if (status == "pin")       text = "SIM locked";
			else if (status == "searching") text = "Searching";
			else if (status == "denied")    text = "Not allowed on the network";
			else if (status == "off" || !status.valid()) text = "Modem off";
			else {
				Text const net { oper, tech.valid() ? " " : "", tech };
				if (!on)                     text = Text(net, ", data off");
				else if (data == "active")   text = Text(net, ", data connected");
				else if (data == "failed")   text = Text(net, ", data failed");
				else                         text = Text(net, ", data connecting");
			}
		});
		return text;
	}

	/* GNSS, "enabled" is missing, no, partly, or yes */
	Text _gnss_text(Value const &enabled) const
	{
		if (enabled == "missing" || !enabled.valid()) return "Not available";
		if (enabled == "no")                          return "Off";
		Text text { "On, idle" };
		_state.node().with_optional_sub_node("gnss", [&] (Node const &g) {
			Value const use = g.attribute_value("use", Value());
			if (use == "gnss") text = "On, in use (GNSS)";
			if (use == "cell") text = "On, in use (cells)"; });
		return text;
	}

	/*
	 * What the location service uses for its apps: the cells, or GNSS,
	 * whose receiver runs only while an app asks for it
	 */
	Text _gnss_status(Value const &enabled) const
	{
		if (enabled == "missing" || !enabled.valid()) return "Not available";
		if (enabled == "no")                          return "Off";
		Text text { "Idle, no app needs the location" };
		_state.node().with_optional_sub_node("gnss", [&] (Node const &g) {
			Value    const use     = g.attribute_value("use", Value());
			unsigned const clients = g.attribute_value("clients", 0u);
			if (use == "cell")
				text = Text("Positions from the cells for ", clients,
				            clients == 1 ? " app" : " apps");
			if (use != "gnss") return;
			if (!g.attribute_value("active", false)) {
				text = "Starting GNSS";
				return;
			}
			Value const fix = g.attribute_value("fix", Value("none"));
			unsigned const used    = g.attribute_value("used",    0u);
			unsigned const visible = g.attribute_value("visible", 0u);
			if (fix == "none") text = Text("Searching, ", visible, " satellites in view");
			else               text = Text(fix, " fix with ", used, " satellites"); });
		return text;
	}

	Value _gnss_enabled() const
	{
		Value enabled { "missing" };
		_state.node().with_optional_sub_node("gnss", [&] (Node const &g) {
			enabled = g.attribute_value("enabled", enabled); });
		return enabled;
	}

	bool _data_on() const
	{
		bool on = false;
		_mobile([&] (Node const &m) {
			on = m.attribute_value("data", Value()) == "on"; });
		return on;
	}


	/*
	 * Start page, Network & internet, and Location
	 */

	Row _home_network { }, _home_location { }, _home_display { }, _home_about { };
	Row _wifi_row { }, _data_row { }, _gnss_row { }, _gnss_status_row { };

	static void _wifi_switched(lv_event_t *e)
	{
		Main &main = _main(e);
		bool const on = lv_obj_has_state(lv_event_get_current_target_obj(e), LV_STATE_CHECKED);
		main._send(on ? "wifi_on" : "wifi_off");
	}

	static void _data_switched(lv_event_t *e)
	{
		Main &main = _main(e);
		bool const on = lv_obj_has_state(lv_event_get_current_target_obj(e), LV_STATE_CHECKED);
		main._send(on ? "data_on" : "data_off");
	}

	static void _gnss_switched(lv_event_t *e)
	{
		Main &main = _main(e);
		bool const on = lv_obj_has_state(lv_event_get_current_target_obj(e), LV_STATE_CHECKED);
		main._send(on ? "gnss_on" : "gnss_off");
	}

	void _create_home()
	{
		lv_obj_t *content = nullptr;
		_home = _page("Settings", nullptr, content);

		_home_network = _row(content, LV_SYMBOL_WIFI,     "Network & internet", false, _go_network);
		_home_location = _row(content, LV_SYMBOL_GPS,     "Location",           false, _go_location);
		_home_display = _row(content, LV_SYMBOL_EYE_OPEN, "Display",            false, _go_display);
		_row(content, LV_SYMBOL_VOLUME_MAX, "Sound", false, _go_sound);
		_home_about   = _row(content, LV_SYMBOL_CALL,     "About phone",        false, _go_about);

		_network = _page("Network & internet", _go_home, content);

		_wifi_row = _row(content, LV_SYMBOL_WIFI, "Wi-Fi", true, _go_wifi);
		lv_obj_add_event_cb(_wifi_row.toggle, _wifi_switched, LV_EVENT_VALUE_CHANGED, this);

		_data_row = _row(content, LV_SYMBOL_SHUFFLE, "Mobile data", true, nullptr);
		lv_obj_add_event_cb(_data_row.toggle, _data_switched, LV_EVENT_VALUE_CHANGED, this);

		_location = _page("Location", _go_home, content);

		_gnss_row = _row(content, LV_SYMBOL_GPS, "Use location", true, nullptr);
		lv_obj_add_event_cb(_gnss_row.toggle, _gnss_switched, LV_EVENT_VALUE_CHANGED, this);

		_gnss_status_row = _row(content, nullptr, "Status", false, nullptr);
	}

	void _update_home()
	{
		Wifi const w = _wifi_state();

		_subtitle(_home_network, Text("Wi-Fi: ", _wifi_text(w), " · ",
		                              _data_on() ? "data on" : "data off").string());
		Value const gnss = _gnss_enabled();
		_subtitle(_home_location, _gnss_text(gnss).string());
		_subtitle(_gnss_row, gnss == "missing" ? "Not available"
		                   : gnss == "no"      ? "Off" : "Apps may use the location");
		_set_switch(_gnss_row, gnss == "yes" || gnss == "partly", gnss != "missing");
		_subtitle(_gnss_status_row, _gnss_status(gnss).string());

		_subtitle(_home_display, Text("Screen timeout: ", _timeout_text()).string());
		_subtitle(_home_about, _state.node().attribute_value("model", Value()).string());

		_subtitle(_wifi_row, _wifi_text(w).string());
		_set_switch(_wifi_row, w.driver == "on", w.driver.valid() && w.driver != "missing");

		bool const telephony = _mobile([] (Node const &) { });
		_subtitle(_data_row, _mobile_text().string());
		_set_switch(_data_row, _data_on(), telephony);
	}


	/*
	 * Wi-Fi
	 */

	struct Ap
	{
		Ssid  ssid { };
		bool  open = false, saved = false;
		unsigned quality = 0;
	};

	static constexpr unsigned MAX_APS = 32;

	Ap       _aps[MAX_APS] { };
	unsigned _num_aps = 0;
	Ssid     _saved_ssids[MAX_APS] { };
	unsigned _num_saved = 0;

	Row       _use_wifi { };
	lv_obj_t *_ap_list = nullptr, *_ap_section = nullptr;
	Row       _saved_row { };
	lv_obj_t *_saved_list = nullptr;

	static void _ap_clicked(lv_event_t *e) { _main(e)._ap_tapped(_index(e)); }

	void _ap_tapped(unsigned i)
	{
		if (i >= _num_aps)
			return;
		Ap   const &ap = _aps[i];
		Wifi const  w  = _wifi_state();

		if (w.in_use() && w.ssid == ap.ssid) {
			_offer(ap.ssid, true, ap.saved);
			return;
		}
		if (ap.open || ap.saved) {
			_send("wifi_connect", ap.ssid);
			return;
		}
		_ask_passphrase(ap.ssid);
	}

	static void _saved_clicked(lv_event_t *e)
	{
		Main &main = _main(e);
		unsigned const i = _index(e);
		if (i < main._num_saved)
			main._offer(main._saved_ssids[i], main._wifi_state().ssid == main._saved_ssids[i], true);
	}

	void _create_wifi()
	{
		lv_obj_t *content = nullptr;
		_wifi = _page("Wi-Fi", _go_network, content);

		_use_wifi = _row(content, nullptr, "Use Wi-Fi", true, nullptr);
		lv_obj_add_event_cb(_use_wifi.toggle, _wifi_switched, LV_EVENT_VALUE_CHANGED, this);

		_ap_section = _section(content, "Networks");
		_ap_list = _column(content);

		_saved_row = _row(content, LV_SYMBOL_LIST, "Saved networks", false, _go_saved);

		_saved = _page("Saved networks", _go_wifi, content);
		_saved_list = _column(content);
	}

	void _update_wifi()
	{
		Wifi const w  = _wifi_state();
		bool const on = (w.driver == "on");

		_set_switch(_use_wifi, on, w.driver.valid() && w.driver != "missing");
		_subtitle(_use_wifi, on ? "" : _wifi_text(w).string());

		/* the access points, the one in use first */
		_num_aps = 0;
		auto add = [&] (Node const &ap) {
			if (_num_aps == MAX_APS)
				return;
			_aps[_num_aps++] = {
				.ssid    = ap.attribute_value("ssid", Ssid()),
				.open    = ap.attribute_value("protection", Value()) == "NONE",
				.saved   = ap.attribute_value("saved", false),
				.quality = ap.attribute_value("quality", 0u) }; };

		_num_saved = 0;
		_state.node().with_optional_sub_node("wifi", [&] (Node const &wifi) {
			wifi.for_each_sub_node("accesspoint", [&] (Node const &ap) {
				if (w.in_use() && ap.attribute_value("ssid", Ssid()) == w.ssid)
					add(ap); });
			wifi.for_each_sub_node("accesspoint", [&] (Node const &ap) {
				if (!w.in_use() || ap.attribute_value("ssid", Ssid()) != w.ssid)
					add(ap); });
			wifi.for_each_sub_node("saved", [&] (Node const &s) {
				if (_num_saved < MAX_APS)
					_saved_ssids[_num_saved++] = s.attribute_value("ssid", Ssid()); }); });

		/* rebuilt, at the same scroll position */
		lv_obj_t *const scroller = lv_obj_get_parent(_ap_list);
		int32_t const scroll_y = lv_obj_get_scroll_y(scroller);

		lv_obj_clean(_ap_list);
		lv_obj_set_hidden(_ap_section, !on);
		lv_obj_set_hidden(_ap_list,    !on);

		for (unsigned i = 0; on && i < _num_aps; i++) {
			Ap const &ap = _aps[i];
			Row const row = _row(_ap_list, LV_SYMBOL_WIFI, ap.ssid.string(), false,
			                     _ap_clicked, (void *)uintptr_t(i));

			/* the signal as the brightness of the icon */
			lv_obj_set_style_text_opa(row.icon,
				lv_opa_t(LV_OPA_30 + (LV_OPA_COVER - LV_OPA_30)*Genode::min(ap.quality, 100u)/100), 0);

			bool const current = w.in_use() && w.ssid == ap.ssid;
			Text const text = current ? (w.auth_failure       ? Text("Wrong password")
			                           : w.state == "connected" ? Text("Connected")
			                                                    : Text("Connecting"))
			                : ap.saved ? Text("Saved")
			                : ap.open  ? Text("Open") : Text("Secured");
			_subtitle(row, text.string());
			if (current && w.state == "connected")
				lv_obj_set_style_text_color(row.subtitle, lv_palette_lighten(LV_PALETTE_BLUE, 2), 0);
		}
		if (on && !_num_aps) {
			Row const row = _row(_ap_list, nullptr, "Searching", false, nullptr);
			lv_obj_set_style_text_color(row.title, _grey(), 0);
		}

		lv_obj_update_layout(scroller);
		lv_obj_scroll_to_y(scroller, scroll_y, LV_ANIM_OFF);

		_subtitle(_saved_row, _num_saved == 1 ? "1 network"
		                    : Text(_num_saved, " networks").string());

		lv_obj_clean(_saved_list);
		for (unsigned i = 0; i < _num_saved; i++)
			_row(_saved_list, LV_SYMBOL_WIFI, _saved_ssids[i].string(), false,
			     _saved_clicked, (void *)uintptr_t(i));
		if (!_num_saved) {
			Row const row = _row(_saved_list, nullptr, "No saved networks", false, nullptr);
			lv_obj_set_style_text_color(row.title, _grey(), 0);
		}
	}


	/*
	 * The passphrase of an access point
	 */

	lv_obj_t *_ask = nullptr, *_ask_title = nullptr, *_passphrase = nullptr,
	         *_show_check = nullptr;
	Ssid      _ask_ssid { };

	void _ask_passphrase(Ssid const &ssid)
	{
		_ask_ssid = ssid;
		lv_label_set_text(_ask_title, ssid.string());
		lv_textarea_set_text(_passphrase, "");
		lv_obj_set_hidden(_ask, false);
		lv_group_focus_obj(_passphrase);
	}

	void _close_ask()
	{
		/* nothing typed from now on belongs to the passphrase */
		lv_textarea_set_text(_passphrase, "");
		lv_obj_set_hidden(_ask, true);
		_ask_ssid = Ssid();
	}

	static void _ask_cancel(lv_event_t *e) { _main(e)._close_ask(); }

	static void _ask_connect(lv_event_t *e)
	{
		Main &main = _main(e);
		if (!main._ask_ssid.valid())
			return;

		char const *text = lv_textarea_get_text(main._passphrase);
		size_t const len = Genode::strlen(text);
		if (len < 8 || len > 63) {
			main._note("A password has 8 to 63 characters");
			return;
		}
		main._send("wifi_connect", main._ask_ssid, text);
		main._close_ask();
	}

	static void _ask_show(lv_event_t *e)
	{
		Main &main = _main(e);
		lv_textarea_set_password_mode(main._passphrase,
			!lv_obj_has_state(main._show_check, LV_STATE_CHECKED));
	}

	lv_obj_t *_overlay()
	{
		lv_obj_t *obj = _plain(_screen);
		lv_obj_set_size(obj, lv_pct(100), lv_pct(100));
		lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(obj, lv_obj_get_style_bg_color(_screen, LV_PART_MAIN), 0);
		lv_obj_set_style_pad_all(obj, _px(48), 0);
		lv_obj_set_style_pad_row(obj, _px(40), 0);
		lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_hidden(obj, true);
		return obj;
	}

	lv_obj_t *_button(lv_obj_t *parent, char const *text, lv_event_cb_t cb)
	{
		lv_obj_t *button = lv_button_create(parent);
		lv_obj_set_style_pad_hor(button, _px(48), 0);
		lv_obj_set_style_pad_ver(button, _px(28), 0);
		lv_label_set_text(lv_label_create(button), text);
		lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, this);
		lv_group_remove_obj(button);
		return button;
	}

	void _create_ask()
	{
		_ask = _overlay();

		_ask_title = lv_label_create(_ask);
		lv_obj_set_width(_ask_title, lv_pct(100));
		lv_obj_set_style_text_font(_ask_title, _title_font, 0);
		lv_label_set_long_mode(_ask_title, LV_LABEL_LONG_MODE_DOTS);

		_passphrase = lv_textarea_create(_ask);
		lv_obj_set_width(_passphrase, lv_pct(100));
		lv_textarea_set_one_line(_passphrase, true);
		lv_textarea_set_password_mode(_passphrase, true);
		lv_textarea_set_placeholder_text(_passphrase, "Password");
		lv_textarea_set_max_length(_passphrase, 63);
		lv_obj_add_event_cb(_passphrase, _ask_connect, LV_EVENT_READY, this);

		_show_check = lv_checkbox_create(_ask);
		lv_checkbox_set_text(_show_check, "Show password");
		lv_obj_add_event_cb(_show_check, _ask_show, LV_EVENT_VALUE_CHANGED, this);
		lv_group_remove_obj(_show_check);

		lv_obj_t *buttons = _plain(_ask);
		lv_obj_set_size(buttons, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(buttons, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(buttons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(buttons, _px(32), 0);
		_button(buttons, "Cancel",  _ask_cancel);
		_button(buttons, "Connect", _ask_connect);
	}


	/*
	 * Disconnect from or forget a network
	 */

	lv_obj_t *_offer_box = nullptr, *_offer_title = nullptr,
	         *_offer_disconnect = nullptr, *_offer_forget = nullptr;
	Ssid      _offer_ssid { };

	void _offer(Ssid const &ssid, bool in_use, bool saved)
	{
		_offer_ssid = ssid;
		lv_label_set_text(_offer_title, ssid.string());
		lv_obj_set_hidden(_offer_disconnect, !in_use);
		lv_obj_set_hidden(_offer_forget,     !saved);
		lv_obj_set_hidden(_offer_box, false);
	}

	static void _offer_close(lv_event_t *e) { lv_obj_set_hidden(_main(e)._offer_box, true); }

	static void _offer_disconnected(lv_event_t *e)
	{
		Main &main = _main(e);
		main._send("wifi_disconnect");
		lv_obj_set_hidden(main._offer_box, true);
	}

	static void _offer_forgot(lv_event_t *e)
	{
		Main &main = _main(e);
		main._send("wifi_forget", main._offer_ssid);
		lv_obj_set_hidden(main._offer_box, true);
	}

	void _create_offer()
	{
		_offer_box = _overlay();

		_offer_title = lv_label_create(_offer_box);
		lv_obj_set_width(_offer_title, lv_pct(100));
		lv_obj_set_style_text_font(_offer_title, _title_font, 0);
		lv_label_set_long_mode(_offer_title, LV_LABEL_LONG_MODE_DOTS);

		_offer_disconnect = _button(_offer_box, "Disconnect", _offer_disconnected);
		_offer_forget     = _button(_offer_box, "Forget",     _offer_forgot);
		_button(_offer_box, "Cancel", _offer_close);

		/* the buttons as wide as the box */
		for (uint32_t i = 1; i < lv_obj_get_child_count(_offer_box); i++)
			lv_obj_set_width(lv_obj_get_child(_offer_box, int32_t(i)), lv_pct(100));
	}


	/*
	 * Display
	 */

	struct Timeout { unsigned s; char const *text; };

	static constexpr Timeout _timeouts[] {
		{ 15, "15 seconds" }, { 30, "30 seconds" }, { 60, "1 minute" },
		{ 120, "2 minutes" }, { 300, "5 minutes" }, { 600, "10 minutes" },
		{ 1800, "30 minutes" }, { 0, "Never" } };

	enum { NUM_TIMEOUTS = sizeof(_timeouts)/sizeof(_timeouts[0]) };

	Row _timeout_rows[NUM_TIMEOUTS] { };

	/* the timeout of "settings", false without one */
	bool _timeout_s(unsigned &s) const
	{
		bool found = false;
		_state.node().with_optional_sub_node("screen", [&] (Node const &screen) {
			found = screen.has_attribute("timeout_s");
			s     = screen.attribute_value("timeout_s", 0u); });
		return found;
	}

	Text _timeout_text() const
	{
		unsigned s = 0;
		if (!_timeout_s(s))
			return "Unknown";
		for (Timeout const &t : _timeouts)
			if (t.s == s)
				return t.text;
		return Text(s, " seconds");
	}

	static void _timeout_clicked(lv_event_t *e)
	{
		Main &main = _main(e);
		unsigned const s = _timeouts[_index(e)].s;
		main._send("screen_timeout", Ssid(), nullptr, Value(s));
	}

	void _create_display()
	{
		lv_obj_t *content = nullptr;
		_display = _page("Display", _go_home, content);

		_section(content, "Screen timeout");
		for (unsigned i = 0; i < NUM_TIMEOUTS; i++) {
			_timeout_rows[i] = _row(content, "", _timeouts[i].text, false,
			                        _timeout_clicked, (void *)uintptr_t(i));
			_subtitle(_timeout_rows[i], "");
		}
	}

	void _update_display()
	{
		unsigned s = 0;
		bool const known = _timeout_s(s);
		for (unsigned i = 0; i < NUM_TIMEOUTS; i++)
			lv_label_set_text(_timeout_rows[i].icon,
			                  known && _timeouts[i].s == s ? LV_SYMBOL_OK : "");
	}


	/*
	 * Sound
	 */

	lv_obj_t *_media_slider = nullptr, *_call_slider = nullptr;

	unsigned _volume_request_id = 0;

	static void _volume_changed(lv_event_t *e)
	{
		Main &main = _main(e);
		lv_obj_t const * const slider = lv_event_get_target_obj(e);

		main._volume_request.generate([&] (Genode::Generator &g) {
			g.attribute("id", ++main._volume_request_id);
			g.attribute(slider == main._media_slider ? "media_volume" : "volume",
			            int(lv_slider_get_value(slider))); });
	}

	lv_obj_t *_slider(lv_obj_t *content, char const *symbol, char const *title, int max)
	{
		Row const row = _row(content, symbol, title, false, nullptr);

		/* in place of the subtitle, with room for the knob */
		lv_obj_set_hidden(row.subtitle, true);
		lv_obj_t *texts = lv_obj_get_parent(row.title);
		lv_obj_set_style_pad_row(texts, _px(40), 0);
		lv_obj_set_style_pad_bottom(texts, _px(48), 0);
		lv_obj_set_style_pad_hor(texts, _px(24), 0);

		lv_obj_t *slider = lv_slider_create(texts);
		lv_obj_set_width(slider, lv_pct(100));
		lv_obj_set_height(slider, _px(24));
		lv_obj_set_ext_click_area(slider, _px(40));
		lv_slider_set_range(slider, 0, max);
		lv_obj_add_event_cb(slider, _volume_changed, LV_EVENT_VALUE_CHANGED, this);
		lv_group_remove_obj(slider);
		return slider;
	}

	void _create_sound()
	{
		lv_obj_t *content = nullptr;
		_sound = _page("Sound", _go_home, content);

		/* the steps of the shell */
		_media_slider = _slider(content, LV_SYMBOL_VOLUME_MAX, "Media volume", 15);
		_call_slider  = _slider(content, LV_SYMBOL_CALL,       "Call volume",   6);

		/* show the present levels */
		Genode::Signal_transmitter(_volume_handler).submit();
	}

	void _handle_volume()
	{
		if (_runtime.in_lvgl()) {
			Genode::Signal_transmitter(_volume_handler).submit();
			return;
		}
		_volume.update();

		/* a slider under the finger is ahead of the shell */
		auto show = [&] (lv_obj_t *slider, char const *attr) {
			if (slider && !lv_slider_is_dragged(slider))
				lv_slider_set_value(slider, _volume.node().attribute_value(attr, 0),
				                    LV_ANIM_OFF); };

		show(_media_slider, "media_volume");
		show(_call_slider,  "volume");
		_runtime.run();
	}

	Genode::Signal_handler<Main> _volume_handler {
		_env.ep(), *this, &Main::_handle_volume };


	/*
	 * About phone
	 */

	Row _about_model { }, _about_version { }, _about_storage { },
	    _about_ip { }, _about_mobile { };

	void _create_about()
	{
		lv_obj_t *content = nullptr;
		_about = _page("About phone", _go_home, content);

		_about_model   = _row(content, nullptr, "Model",          false, nullptr);
		_about_version = _row(content, nullptr, "MüesliOS version", false, nullptr);
		_about_storage = _row(content, nullptr, "Storage",        false, nullptr);
		_about_ip      = _row(content, nullptr, "IP address",     false, nullptr);
		_about_mobile  = _row(content, nullptr, "Mobile network", false, nullptr);

		Row const *rows[] = { &_about_model, &_about_version, &_about_storage,
		                      &_about_ip, &_about_mobile };
		for (Row const *r : rows)
			lv_obj_set_hidden(r->icon, true);
	}

	void _update_about()
	{
		Node const &state = _state.node();

		auto text = [&] (char const *attr, char const *fallback) {
			Value const v = state.attribute_value(attr, Value());
			return v.valid() ? v : Value(fallback); };

		Value const storage = text("storage", "ram");

		_subtitle(_about_model,   text("model",   "Unknown").string());
		_subtitle(_about_version, text("version", "Unknown").string());
		_subtitle(_about_storage, storage == "ram" ? "RAM (nothing kept after a reboot)"
		                                           : storage.string());

		Wifi const w = _wifi_state();
		_subtitle(_about_ip, w.ipv4.valid() ? w.ipv4.string() : "Unavailable");

		Value oper { };
		_mobile([&] (Node const &m) { oper = m.attribute_value("operator", Value()); });
		_subtitle(_about_mobile, oper.valid() ? oper.string() : "Unavailable");
	}


	void _update()
	{
		if (!_home)
			return;
		_update_home();
		_update_wifi();
		_update_display();
		_update_about();
	}

	void _handle_state()
	{
		if (_runtime.in_lvgl()) {
			Genode::Signal_transmitter(_state_handler).submit();
			return;
		}
		_state.update();
		_update();
		_runtime.run();
	}

	Genode::Signal_handler<Main> _state_handler {
		_env.ep(), *this, &Main::_handle_state };

	void create(lv_display_t &display) override
	{
		_width = Genode::max(int32_t(lv_display_get_horizontal_resolution(&display)), 270);

		_title_font = _font(_px(88));
		_text_font  = _font(_px(50));
		_small_font = _font(_px(40));

		lv_theme_t *theme = lv_theme_default_init(&display,
			lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_TEAL),
			true, _text_font);
		lv_display_set_theme(&display, theme);

		_screen = lv_display_get_screen_active(&display);
		lv_obj_set_scrollable(_screen, false);

		_create_home();
		_create_wifi();
		_create_display();
		_create_sound();
		_create_about();
		_create_ask();
		_create_offer();

		_note_label = lv_label_create(_screen);
		lv_obj_set_width(_note_label, lv_pct(90));
		lv_obj_align(_note_label, LV_ALIGN_BOTTOM_MID, 0, -_px(64));
		lv_obj_set_style_pad_all(_note_label, _px(32), 0);
		lv_obj_set_style_radius(_note_label, _px(24), 0);
		lv_obj_set_style_bg_opa(_note_label, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(_note_label, lv_palette_darken(LV_PALETTE_GREY, 3), 0);
		lv_obj_set_style_text_font(_note_label, _small_font, 0);
		lv_label_set_long_mode(_note_label, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_hidden(_note_label, true);

		_note_timer = lv_timer_create(_note_expired, 4000, this);
		lv_timer_pause(_note_timer);

		_sync_timer = lv_timer_create(_sync_expired, 2000, this);
		lv_timer_pause(_sync_timer);

		_show(_home);
		_update();

		lv_display_add_event_cb(&display, _focus_event, LV_EVENT_FOCUSED,   this);
		lv_display_add_event_cb(&display, _focus_event, LV_EVENT_DEFOCUSED, this);
	}

	Lvgl_genode::Runtime _runtime;
	Lvgl_genode::Window  _window;

	Main(Genode::Env &env)
	:
		_env(env), _ttf(env, "LiberationSans-Regular.ttf"),
		_runtime(env), _window(env, _runtime, *this, "")
	{
		_state.sigh(_state_handler);
		_answer.sigh(_answer_handler);
		_volume.sigh(_volume_handler);

		/* a restarted app continues above the ids answered */
		_id = _highest_answered();

		/* a change before the signal handlers were installed */
		_handle_state();
		_handle_volume();
	}

	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;
};


void Libc::Component::construct(Libc::Env &env)
{
	static Faenschterli_settings::Main main(env);
}
