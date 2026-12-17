/*
 * \brief  Sensors app: the test sensors of the ROM "sensors"
 * \date   2026-12-17
 *
 * While the app runs, it requests the sensors (report "sensors_request"
 * at once and every 30 s), and 'sensor_manager' of the pkg sensor_stack
 * reports their latest events as the ROM "sensors":
 *
 *   sensors | active: yes
 *   + sensor | handle: 0x10001 | type: 1 | name: LSM6DSV Accelerometer
 *            | events: 1234 | v0: 0.110 | v1: 0.284 | v2: 9.792
 *
 * One card per sensor: its name, the raw values with their unit, the
 * events per second, and a view where one fits: bars of x, y, and z for
 * the vectors, a compass for the orientation, a bar on a log scale for
 * the light, the altitude of the pressure, near or far for the proximity.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <timer_session/connection.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lvgl_genode.h>

namespace Sensor_test { struct Main; }


struct Sensor_test::Main : Lvgl_genode::Window::Ui
{
	using Value = Genode::String<32>;
	using Name  = Genode::String<64>;
	using Node  = Genode::Node;

	Genode::Env &_env;

	Genode::Attached_rom_dataspace _ttf;
	Genode::Attached_rom_dataspace _rom;

	/*
	 * The request: at once and every 30 s while the app runs
	 */
	enum { REQUEST_INTERVAL_S = 30 };

	Genode::Expanding_reporter _request { _env, "sensors_request", "sensors_request" };

	Timer::Connection _timer { _env };

	unsigned _seq = 0;

	void _submit_request()
	{
		_request.generate([&] (Genode::Generator &g) { g.attribute("seq", ++_seq); });
	}

	Genode::Signal_handler<Main> _request_handler {
		_env.ep(), *this, &Main::_submit_request };

	/*
	 * The cards, one per type of sensor
	 */
	enum class View { VECTOR, COMPASS, LIGHT, PRESSURE, PROXIMITY, NUMBER, ROTATION, TEMPERATURE };

	struct Kind
	{
		int32_t     type;
		char const *title, *unit;
		View        view;
		float       range;    /* of the bars */
		unsigned    values;   /* shown */
	};

	static constexpr unsigned KINDS = 10;

	static Kind const &_kind(unsigned i)
	{
		static Kind const kinds[KINDS] = {
			{ 1,     "Accelerometer",      "m/s\xc2\xb2", View::VECTOR,      20,   3 },
			{ 4,     "Gyroscope",          "rad/s",       View::VECTOR,      5,    3 },
			{ 2,     "Magnetometer",       "\xc2\xb5T",   View::VECTOR,      100,  3 },
			{ 3,     "Orientation",        "\xc2\xb0",    View::COMPASS,     0,    3 },
			{ 5,     "Ambient light",      "lx",          View::LIGHT,       0,    1 },
			{ 6,     "Pressure",           "hPa",         View::PRESSURE,    0,    1 },
			{ 8,     "Proximity",          "cm",          View::PROXIMITY,   0,    1 },
			{ 19,    "Step counter",       "steps",       View::NUMBER,      0,    1 },
			{ 27,    "Device orientation", "",            View::ROTATION,    0,    1 },
			{ 65539, "Barometer temperature", "\xc2\xb0" "C", View::TEMPERATURE, 0, 1 },
		};
		return kinds[i];
	}

	static constexpr int32_t COMPASS = 240;

	struct Card
	{
		lv_obj_t *box = nullptr, *name = nullptr, *raw = nullptr, *rate = nullptr,
		         *big = nullptr, *bars[3] { }, *needle = nullptr;

		lv_point_precise_t needle_points[2] { };

		bool          seen = false;
		unsigned long events = 0;
		uint32_t      events_ms = 0;
		float         per_s = 0;
	};

	Card _cards[KINDS] { };

	lv_obj_t *_page = nullptr, *_status = nullptr;

	lv_font_t *_big_font = nullptr, *_small_font = nullptr;

	lv_font_t *_font(int32_t px)
	{
		lv_font_t *font = lv_tiny_ttf_create_data(_ttf.local_addr<void>(), _ttf.size(), px);
		font->fallback = &lv_font_montserrat_48;
		return font;
	}

	static lv_obj_t *_plain(lv_obj_t *parent)
	{
		lv_obj_t *obj = lv_obj_create(parent);
		lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(obj, 0, 0);
		lv_obj_set_style_radius(obj, 0, 0);
		lv_obj_set_style_pad_all(obj, 0, 0);
		lv_obj_set_scrollable(obj, false);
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
		return row;
	}

	static lv_color_t _axis_color(unsigned axis)
	{
		static lv_palette_t const colors[] = {
			LV_PALETTE_RED, LV_PALETTE_GREEN, LV_PALETTE_LIGHT_BLUE };
		return lv_palette_main(colors[axis]);
	}

	static lv_obj_t *_bar(lv_obj_t *parent, int32_t min, int32_t max, lv_color_t color)
	{
		lv_obj_t *bar = lv_bar_create(parent);
		lv_obj_set_size(bar, lv_pct(100), 28);
		lv_bar_set_range(bar, min, max);
		if (min < 0) lv_bar_set_mode(bar, LV_BAR_MODE_SYMMETRICAL);
		lv_obj_set_style_bg_color(bar, color, LV_PART_INDICATOR);
		lv_obj_set_style_anim_duration(bar, 0, 0);
		return bar;
	}

	void _create_card(unsigned i)
	{
		Kind const &k = _kind(i);
		Card &c = _cards[i];

		c.box = lv_obj_create(_page);
		lv_obj_set_size(c.box, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(c.box, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_all(c.box, 20, 0);
		lv_obj_set_style_pad_row(c.box, 12, 0);
		lv_obj_set_scrollable(c.box, false);
		lv_obj_set_hidden(c.box, true);

		lv_obj_t *head = _row(c.box, 16);
		lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_t *title = lv_label_create(head);
		lv_label_set_text(title, k.title);
		c.rate = lv_label_create(head);
		lv_obj_set_style_text_font(c.rate, _small_font, 0);
		lv_obj_set_style_text_color(c.rate, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(c.rate, "");

		c.name = lv_label_create(c.box);
		lv_obj_set_style_text_font(c.name, _small_font, 0);
		lv_obj_set_style_text_color(c.name, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(c.name, "");

		c.raw = lv_label_create(c.box);
		lv_obj_set_style_text_font(c.raw, _small_font, 0);
		lv_label_set_text(c.raw, "\xe2\x80\x94");

		switch (k.view) {
		case View::VECTOR:
			for (unsigned a = 0; a < 3; a++) {
				int32_t const r = int32_t(k.range*100);
				c.bars[a] = _bar(c.box, -r, r, _axis_color(a));
			}
			break;

		case View::COMPASS:
		{
			lv_obj_t *dial = _plain(c.box);
			lv_obj_set_size(dial, COMPASS, COMPASS);
			lv_obj_set_style_radius(dial, LV_RADIUS_CIRCLE, 0);
			lv_obj_set_style_border_width(dial, 3, 0);
			lv_obj_set_style_border_color(dial, lv_palette_main(LV_PALETTE_GREY), 0);
			lv_obj_set_style_align(dial, LV_ALIGN_CENTER, 0);
			lv_obj_t *north = lv_label_create(dial);
			lv_obj_set_style_text_font(north, _small_font, 0);
			lv_label_set_text(north, "N");
			lv_obj_align(north, LV_ALIGN_TOP_MID, 0, 6);
			c.needle_points[0] = c.needle_points[1] = { COMPASS/2, COMPASS/2 };
			c.needle = lv_line_create(dial);
			lv_obj_set_pos(c.needle, 0, 0);
			lv_obj_set_size(c.needle, COMPASS, COMPASS);
			lv_line_set_points(c.needle, c.needle_points, 2);
			lv_obj_set_style_line_width(c.needle, 8, 0);
			lv_obj_set_style_line_rounded(c.needle, true, 0);
			lv_obj_set_style_line_color(c.needle, lv_palette_main(LV_PALETTE_RED), 0);
			break;
		}
		case View::LIGHT:
			/* log10 of the lux in tenths, 1 lx to 100000 lx */
			c.bars[0] = _bar(c.box, 0, 50, lv_palette_main(LV_PALETTE_AMBER));
			break;

		case View::TEMPERATURE:
			c.bars[0] = _bar(c.box, 0, 60, lv_palette_main(LV_PALETTE_DEEP_ORANGE));
			break;

		case View::PRESSURE:
		case View::PROXIMITY:
		case View::NUMBER:
		case View::ROTATION:
			c.big = lv_label_create(c.box);
			lv_obj_set_style_text_font(c.big, _big_font, 0);
			lv_label_set_text(c.big, "\xe2\x80\x94");
			break;
		}
	}

	static float _value(Node const &n, char const *attr)
	{
		Value const v = n.attribute_value(attr, Value());
		return v.length() > 1 ? strtof(v.string(), nullptr) : 0.0f;
	}

	void _update_card(unsigned i, Node const &s)
	{
		Kind const &k = _kind(i);
		Card &c = _cards[i];

		lv_obj_set_hidden(c.box, false);
		lv_label_set_text_fmt(c.name, "%s, type %d",
		                      s.attribute_value("name", Name()).string(), int(k.type));

		/* events per second, from the count of the report */
		unsigned long const events = s.attribute_value("events", 0UL);
		uint32_t const now = lv_tick_get();
		if (!c.seen || now - c.events_ms >= 1000) {
			if (c.seen)
				c.per_s = float(events - c.events)*1000.0f/float(now - c.events_ms);
			c.seen      = true;
			c.events    = events;
			c.events_ms = now;
			lv_label_set_text_fmt(c.rate, "%lu events, %.1f/s", events, double(c.per_s));
		}

		if (!s.has_attribute("v0")) {
			lv_label_set_text(c.raw, "no event yet");
			return;
		}

		float v[3] { };
		for (unsigned a = 0; a < 3; a++) {
			char const *names[] = { "v0", "v1", "v2" };
			v[a] = _value(s, names[a]);
		}

		/* the raw values as reported */
		char raw[128];
		if (k.values == 3)
			snprintf(raw, sizeof(raw), "x %s  y %s  z %s %s",
			         s.attribute_value("v0", Value()).string(),
			         s.attribute_value("v1", Value()).string(),
			         s.attribute_value("v2", Value()).string(), k.unit);
		else
			snprintf(raw, sizeof(raw), "%s %s",
			         s.attribute_value("v0", Value()).string(), k.unit);
		lv_label_set_text(c.raw, raw);

		switch (k.view) {
		case View::VECTOR:
		{
			for (unsigned a = 0; a < 3; a++)
				lv_bar_set_value(c.bars[a], int32_t(v[a]*100), LV_ANIM_OFF);
			float const m = sqrtf(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
			if (k.type == 2) {
				/* the heading of a phone lying flat: the field's direction in x-y */
				float heading = atan2f(-v[0], v[1])*180.0f/float(M_PI);
				if (heading < 0) heading += 360;
				snprintf(raw + strlen(raw), sizeof(raw) - strlen(raw),
				         "   |B| %.1f, heading %.0f\xc2\xb0", double(m), double(heading));
			} else
				snprintf(raw + strlen(raw), sizeof(raw) - strlen(raw),
				         "   |v| %.2f", double(m));
			lv_label_set_text(c.raw, raw);
			break;
		}
		case View::COMPASS:
		{
			snprintf(raw, sizeof(raw), "azimuth %.0f\xc2\xb0  pitch %.0f\xc2\xb0  roll %.0f\xc2\xb0",
			         double(v[0]), double(v[1]), double(v[2]));
			lv_label_set_text(c.raw, raw);

			/* the needle points north: against the azimuth of the phone */
			float const a = -v[0]*float(M_PI)/180.0f;
			int32_t const r = COMPASS/2 - 30;
			c.needle_points[1] = { int32_t(COMPASS/2 + r*sinf(a)),
			                       int32_t(COMPASS/2 - r*cosf(a)) };
			lv_line_set_points(c.needle, c.needle_points, 2);
			break;
		}
		case View::LIGHT:
		{
			float const lux = v[0] > 1 ? v[0] : 1;
			lv_bar_set_value(c.bars[0], int32_t(log10f(lux)*10), LV_ANIM_OFF);
			break;
		}
		case View::TEMPERATURE:
			lv_bar_set_value(c.bars[0], int32_t(v[0]), LV_ANIM_OFF);
			break;

		case View::PRESSURE:
		{
			/* altitude of the standard atmosphere, for 1013.25 hPa at sea level */
			float const alt = 44330.0f*(1.0f - powf(v[0]/1013.25f, 0.1903f));
			lv_label_set_text_fmt(c.big, "%.0f m", double(alt));
			break;
		}
		case View::PROXIMITY:
		{
			bool const near = v[0] < 5.0f;
			lv_label_set_text(c.big, near ? "NEAR" : "FAR");
			lv_obj_set_style_text_color(c.big, lv_palette_main(
				near ? LV_PALETTE_RED : LV_PALETTE_GREEN), 0);
			break;
		}
		case View::NUMBER:
			lv_label_set_text(c.big, s.attribute_value("v0", Value()).string());
			break;

		case View::ROTATION:
		{
			static char const *names[] = { "Portrait", "Landscape (left)",
			                               "Upside down", "Landscape (right)" };
			unsigned const r = unsigned(v[0]);
			lv_label_set_text(c.big, r < 4 ? names[r] : "?");
			break;
		}
		}
	}

	void _update()
	{
		if (!_page) return;

		Node const state = _rom.node();
		bool const active = state.attribute_value("active", false);
		unsigned found = 0;

		state.for_each_sub_node("sensor", [&] (Node const &s) {
			int32_t const type = s.attribute_value("type", 0);
			for (unsigned i = 0; i < KINDS; i++)
				if (_kind(i).type == type) { _update_card(i, s); found++; }
		});

		lv_label_set_text(_status, !found ? "Waiting for the sensors\xe2\x80\xa6"
		                         : active ? "" : "Sensors inactive, requested\xe2\x80\xa6");
	}

	void _handle_sensors()
	{
		if (_runtime.in_lvgl()) {
			Genode::Signal_transmitter(_sensors_handler).submit();
			return;
		}
		_rom.update();
		Libc::with_libc([&] { _update(); });
		_runtime.run();
	}

	Genode::Signal_handler<Main> _sensors_handler {
		_env.ep(), *this, &Main::_handle_sensors };

	void create(lv_display_t &display) override
	{
		lv_font_t *text_font  = _font(48);
		lv_font_t *title_font = _font(96);
		_big_font   = _font(80);
		_small_font = _font(38);

		lv_theme_t *theme = lv_theme_default_init(&display,
			lv_palette_main(LV_PALETTE_BROWN), lv_palette_main(LV_PALETTE_AMBER),
			true, text_font);
		lv_display_set_theme(&display, theme);

		lv_obj_t *screen = lv_display_get_screen_active(&display);
		lv_obj_set_scrollable(screen, false);

		_page = _plain(screen);
		lv_obj_set_size(_page, lv_pct(100), lv_pct(100));
		lv_obj_set_style_pad_all(_page, 24, 0);
		lv_obj_set_style_pad_row(_page, 20, 0);
		lv_obj_set_flex_flow(_page, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_scrollable(_page, true);

		lv_obj_t *title = lv_label_create(_page);
		lv_obj_set_style_text_font(title, title_font, 0);
		lv_label_set_text(title, "Sensors");

		_status = lv_label_create(_page);
		lv_obj_set_style_text_color(_status, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(_status, "");

		for (unsigned i = 0; i < KINDS; i++)
			_create_card(i);

		Libc::with_libc([&] { _update(); });
	}

	Lvgl_genode::Runtime _runtime;
	Lvgl_genode::Window  _window;

	Main(Genode::Env &env)
	:
		_env(env), _ttf(env, "LiberationSans-Regular.ttf"), _rom(env, "sensors"),
		_runtime(env), _window(env, _runtime, *this, "")
	{
		_timer.sigh(_request_handler);
		_timer.trigger_periodic(REQUEST_INTERVAL_S*1000*1000);
		_submit_request();

		_rom.sigh(_sensors_handler);
		_handle_sensors();
	}

	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;
};


void Libc::Component::construct(Libc::Env &env)
{
	static Sensor_test::Main main(env);
}
