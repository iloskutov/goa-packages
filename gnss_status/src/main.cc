/*
 * \brief  GNSS Status app: the fix and the satellites of 'gnss_state'
 * \author Ivan Loskutov
 * \date   2026-12-14
 *
 * The fix at the top, the satellites below: used ones first, then by
 * C/N0, each with its system, ID, band, a signal bar, elevation, and
 * azimuth. The state is the ROM "gnss_state":
 *
 *   gnss_state | fix: 3d | utc: 2026-12-14 12:35:19 | latitude: 48.1173000
 *              | longitude: 11.5166667 | used: 1 | tracked: 1 | visible: 1
 *     + satellite | system: GPS | id: 4 | band: L1 | cn0: 46 | used: yes
 *
 * Values are shown as given; a missing one as a dash. Below the time of
 * the receiver, the system time (UTC as well), to compare them. While the
 * app is in front, it requests positions of accuracy 'high' from the
 * location service (location_client/request.h): GNSS runs on demand. With
 * another app in front or the screen locked, it neither requests positions
 * nor draws.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <util/reconstructible.h>
#include <location_client/request.h>

#include <time.h>

#include <lvgl_genode.h>

namespace Gnss_status { struct Main; }


struct Gnss_status::Main : Lvgl_genode::Window::Ui
{
	using Value = Genode::String<32>;

	Genode::Env &_env;

	Genode::Attached_rom_dataspace _ttf;
	Genode::Attached_rom_dataspace _rom;

	struct Satellite
	{
		Value system { }, id { }, band { }, cn0 { }, elevation { }, azimuth { };
		bool  used   = false;
		int   tenths = -1;   /* C/N0 in 0.1 dB-Hz, -1: not tracked */
	};

	enum { MAX_SATELLITES = 128 };

	Satellite _sats[MAX_SATELLITES] { };
	unsigned  _count = 0;

	lv_font_t *_font(int32_t px)
	{
		lv_font_t *font = lv_tiny_ttf_create_data(_ttf.local_addr<void>(), _ttf.size(), px);
		font->fallback = &lv_font_montserrat_48;
		return font;
	}

	lv_obj_t *_fix = nullptr, *_utc = nullptr, *_system_time = nullptr, *_latitude = nullptr,
	         *_longitude = nullptr, *_altitude = nullptr, *_speed = nullptr,
	         *_bearing = nullptr, *_dop = nullptr, *_satellites = nullptr,
	         *_list = nullptr;

	/* widths of the columns: system, ID, band, C/N0, elevation, azimuth, used */
	static constexpr int32_t _columns[] = { 140, 90, 110, 300, 110, 120, 60 };

	static lv_obj_t *_plain(lv_obj_t *parent)
	{
		lv_obj_t *obj = lv_obj_create(parent);
		lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(obj, 0, 0);
		lv_obj_set_style_radius(obj, 0, 0);
		lv_obj_set_style_pad_all(obj, 0, 0);
		return obj;
	}

	static lv_obj_t *_row(lv_obj_t *parent, int32_t gap)
	{
		lv_obj_t *row = _plain(parent);
		lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(row, gap, 0);
		lv_obj_set_scrollable(row, false);
		return row;
	}

	static lv_obj_t *_cell(lv_obj_t *row, unsigned column, char const *text)
	{
		lv_obj_t *label = lv_label_create(row);
		lv_obj_set_width(label, _columns[column]);
		lv_label_set_text(label, text);
		return label;
	}

	/* a line "key  value" of the fix, returns the value's label */
	static lv_obj_t *_field(lv_obj_t *parent, char const *key)
	{
		lv_obj_t *row = _row(parent, 24);
		lv_obj_t *k = lv_label_create(row);
		lv_obj_set_width(k, 360);
		lv_obj_set_style_text_color(k, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(k, key);
		lv_obj_t *v = lv_label_create(row);
		lv_obj_set_flex_grow(v, 1);
		return v;
	}

	static char const *_dash(Value const &v) {
		return v.length() > 1 ? v.string() : "\xe2\x80\x94"; }

	static void _set(lv_obj_t *label, Genode::Node const &node,
	                 char const *attr, char const *unit)
	{
		Value const v = node.attribute_value(attr, Value());
		if (v.length() > 1)
			lv_label_set_text_fmt(label, "%s%s", v.string(), unit);
		else
			lv_label_set_text(label, _dash(v));
	}

	/* "46" or "46.5" in tenths, -1 without a number */
	static int _tenths(Value const &v)
	{
		char const *s = v.string();
		int  value = 0;
		bool digit = false;
		for (; *s >= '0' && *s <= '9'; s++, digit = true)
			value = value*10 + (*s - '0');
		value *= 10;
		if (*s == '.' && s[1] >= '0' && s[1] <= '9')
			value += s[1] - '0';
		return digit ? value : -1;
	}

	static bool _before(Satellite const &a, Satellite const &b)
	{
		if (a.used != b.used)
			return a.used;
		return a.tenths > b.tenths;
	}

	struct System { char const *name, *label; lv_palette_t color; };

	static System _system(Value const &name)
	{
		static System const systems[] = {
			{ "GPS",     "GPS", LV_PALETTE_BLUE        },
			{ "GLONASS", "GLO", LV_PALETTE_RED         },
			{ "Galileo", "GAL", LV_PALETTE_INDIGO      },
			{ "BeiDou",  "BDS", LV_PALETTE_DEEP_ORANGE },
			{ "QZSS",    "QZS", LV_PALETTE_PURPLE      },
			{ "NavIC",   "IRN", LV_PALETTE_TEAL        },
			{ "SBAS",    "SBS", LV_PALETTE_BLUE_GREY   } };

		for (System const &s : systems)
			if (name == s.name)
				return s;
		return { "unknown", "?", LV_PALETTE_GREY };
	}

	void _read_satellites(Genode::Node const &state)
	{
		_count = 0;
		state.for_each_sub_node("satellite", [&] (Genode::Node const &n) {
			if (_count == MAX_SATELLITES)
				return;
			Satellite &s = _sats[_count++];
			s.system    = n.attribute_value("system",    Value("unknown"));
			s.id        = n.attribute_value("id",        Value());
			s.band      = n.attribute_value("band",      Value());
			s.cn0       = n.attribute_value("cn0",       Value());
			s.elevation = n.attribute_value("elevation", Value());
			s.azimuth   = n.attribute_value("azimuth",   Value());
			s.used      = n.attribute_value("used",      false);
			s.tenths    = _tenths(s.cn0);
		});

		/* insertion sort, the list is short */
		for (unsigned i = 1; i < _count; i++)
			for (unsigned j = i; j > 0 && _before(_sats[j], _sats[j - 1]); j--) {
				Satellite const t = _sats[j];
				_sats[j] = _sats[j - 1];
				_sats[j - 1] = t;
			}
	}

	void _add_row(Satellite const &s)
	{
		lv_obj_t *row = _row(_list, 8);
		if (s.tenths < 0)
			lv_obj_set_style_text_opa(row, LV_OPA_50, 0);

		System const system = _system(s.system);
		lv_obj_t *sys = _cell(row, 0, system.label);
		lv_obj_set_style_text_align(sys, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_bg_opa(sys, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(sys, lv_palette_darken(system.color, 1), 0);
		lv_obj_set_style_radius(sys, 8, 0);

		_cell(row, 1, _dash(s.id));
		_cell(row, 2, _dash(s.band));

		lv_obj_t *cn0 = _row(row, 8);
		lv_obj_set_width(cn0, _columns[3]);
		lv_obj_t *value = lv_label_create(cn0);
		lv_obj_set_width(value, 90);
		lv_label_set_text(value, _dash(s.cn0));
		lv_obj_t *bar = lv_bar_create(cn0);
		lv_obj_set_flex_grow(bar, 1);
		lv_obj_set_height(bar, 24);
		lv_bar_set_range(bar, 0, 50);
		lv_bar_set_value(bar, s.tenths < 0 ? 0 : s.tenths/10, LV_ANIM_OFF);
		lv_palette_t const color = s.tenths < 200 ? LV_PALETTE_RED
		                         : s.tenths < 300 ? LV_PALETTE_AMBER
		                         :                  LV_PALETTE_GREEN;
		lv_obj_set_style_bg_color(bar, lv_palette_main(color), LV_PART_INDICATOR);

		_cell(row, 4, _dash(s.elevation));
		_cell(row, 5, _dash(s.azimuth));

		lv_obj_t *used = _cell(row, 6, s.used ? LV_SYMBOL_OK : "");
		lv_obj_set_style_text_color(used, lv_palette_main(LV_PALETTE_GREEN), 0);
	}

	void _update()
	{
		Genode::Node const state = _rom.node();
		bool const valid = state.has_type("gnss_state");

		Value const fix = state.attribute_value("fix", Value("none"));
		bool  const fix3 = valid && fix == "3d", fix2 = valid && fix == "2d";
		lv_label_set_text(_fix, fix3 ? "3D fix" : fix2 ? "2D fix" : "No fix");
		lv_obj_set_style_text_color(_fix, lv_palette_main(
			fix3 ? LV_PALETTE_GREEN : fix2 ? LV_PALETTE_AMBER : LV_PALETTE_RED), 0);

		_set(_utc,       state, "utc",         "");

		Libc::with_libc([&] {
			timespec now { };
			tm t { };
			char text[32] = "\xe2\x80\x94";
			if (clock_gettime(CLOCK_REALTIME, &now) == 0 && gmtime_r(&now.tv_sec, &t))
				strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &t);
			lv_label_set_text(_system_time, text); });
		_set(_latitude,  state, "latitude",    "\xc2\xb0");
		_set(_longitude, state, "longitude",   "\xc2\xb0");
		_set(_altitude,  state, "altitude_m",  " m");
		_set(_speed,     state, "speed_mps",   " m/s");
		_set(_bearing,   state, "bearing_deg", "\xc2\xb0");

		lv_label_set_text_fmt(_dop, "%s / %s / %s",
		                      _dash(state.attribute_value("hdop", Value())),
		                      _dash(state.attribute_value("pdop", Value())),
		                      _dash(state.attribute_value("vdop", Value())));
		lv_label_set_text_fmt(_satellites, "%s used / %s tracked / %s visible",
		                      _dash(state.attribute_value("used",    Value())),
		                      _dash(state.attribute_value("tracked", Value())),
		                      _dash(state.attribute_value("visible", Value())));

		lv_obj_clean(_list);
		_read_satellites(state);
		for (unsigned i = 0; i < _count; i++)
			_add_row(_sats[i]);

		if (!_count) {
			lv_obj_t *empty = lv_label_create(_list);
			lv_obj_set_style_text_color(empty, lv_palette_main(LV_PALETTE_GREY), 0);
			lv_label_set_text(empty, valid ? "No satellites in view"
			                               : "Waiting for GNSS\xe2\x80\xa6");
		}
	}

	void _handle_gnss()
	{
		if (_runtime.in_lvgl()) {
			Genode::Signal_transmitter(_gnss_handler).submit();
			return;
		}

		_rom.update();

		/* without a window or behind another app there is nothing to update */
		if (!_list || !_front)
			return;

		_update();
		_runtime.run();
	}

	Genode::Signal_handler<Main> _gnss_handler {
		_env.ep(), *this, &Main::_handle_gnss };

	/* the window got or lost the keyboard focus */
	void _handle_front(bool front)
	{
		if (front == _front)
			return;

		_front = front;
		if (_front) {
			_location_request.construct(_env, "gnss_status", 1000,
			                            Location::Request::HIGH);
			_update();
		} else
			_location_request.destruct();
	}

	static void _focus_event(lv_event_t *e)
	{
		static_cast<Main *>(lv_event_get_user_data(e))
			->_handle_front(lv_event_get_code(e) == LV_EVENT_FOCUSED);
	}

	void create(lv_display_t &display) override
	{
		lv_font_t *text_font  = _font(52);
		lv_font_t *title_font = _font(96);
		lv_font_t *table_font = _font(44);

		lv_theme_t *theme = lv_theme_default_init(&display,
			lv_palette_main(LV_PALETTE_TEAL), lv_palette_main(LV_PALETTE_ORANGE),
			true, text_font);
		lv_display_set_theme(&display, theme);

		lv_obj_t *screen = lv_display_get_screen_active(&display);
		lv_obj_set_scrollable(screen, false);

		lv_obj_t *page = _plain(screen);
		lv_obj_set_size(page, lv_pct(100), lv_pct(100));
		lv_obj_set_style_pad_all(page, 24, 0);
		lv_obj_set_style_pad_row(page, 16, 0);
		lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);

		/* the fix */
		lv_obj_t *header = _row(page, 24);
		lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_t *title = lv_label_create(header);
		lv_obj_set_style_text_font(title, title_font, 0);
		lv_label_set_text(title, "GNSS");
		_fix = lv_label_create(header);
		lv_obj_set_style_text_font(_fix, title_font, 0);

		_utc         = _field(page, "GNSS time");
		_system_time = _field(page, "System time");
		_latitude   = _field(page, "Latitude");
		_longitude  = _field(page, "Longitude");
		_altitude   = _field(page, "Altitude");
		_speed      = _field(page, "Speed");
		_bearing    = _field(page, "Bearing");
		_dop        = _field(page, "H/P/V DOP");
		_satellites = _field(page, "Satellites");

		/* the satellites */
		lv_obj_t *head = _row(page, 8);
		lv_obj_set_style_text_font(head, table_font, 0);
		lv_obj_set_style_text_color(head, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_obj_set_style_pad_top(head, 24, 0);
		char const *names[] = { "Sys", "ID", "Band", "C/N0", "Elev", "Azim", "" };
		for (unsigned i = 0; i < 7; i++)
			_cell(head, i, names[i]);

		_list = _plain(page);
		lv_obj_set_width(_list, lv_pct(100));
		lv_obj_set_flex_grow(_list, 1);
		lv_obj_set_flex_flow(_list, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_row(_list, 12, 0);
		lv_obj_set_style_text_font(_list, table_font, 0);

		_update();

		lv_display_add_event_cb(&display, _focus_event, LV_EVENT_FOCUSED,   this);
		lv_display_add_event_cb(&display, _focus_event, LV_EVENT_DEFOCUSED, this);
	}

	Lvgl_genode::Runtime _runtime;
	Lvgl_genode::Window  _window;

	/* GNSS runs while the app is in front, told by the focus events */
	bool _front = false;
	Genode::Constructible<Location::Request> _location_request { };

	Main(Genode::Env &env)
	:
		_env(env), _ttf(env, "LiberationSans-Regular.ttf"), _rom(env, "gnss_state"),
		_runtime(env), _window(env, _runtime, *this, "")
	{
		_rom.sigh(_gnss_handler);

		/* a change before the signal handler was installed */
		_handle_gnss();
	}

	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;
};


void Libc::Component::construct(Libc::Env &env)
{
	static Gnss_status::Main main(env);
}
