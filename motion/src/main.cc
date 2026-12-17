/*
 * \brief  Motion app: the accelerometer of the ROM "motion"
 * \date   2026-12-17
 *
 * The acceleration of the phone in m/s^2, as the sensor reports it (at
 * rest the reaction to gravity: lying face up, z is +9.8), from the ROM
 * "motion", e.g., the channel of 'sensor_manager' (project
 * 'android-launcher'):
 *
 *   motion
 *     + accelerometer | x: 0.12 | y: -0.31 | z: 9.70
 *
 * At the top the values, their magnitude, and the tilt (pitch about the
 * phone's x axis, roll about its y axis). Below, the vector in two
 * projections: X-Y, the plane of the screen as one looks at it, and Z-Y,
 * the phone seen from its right edge (the screen towards the left). The
 * circle is 1 g. At the bottom, x, y, and z of the last 10 s, sampled every
 * 100 ms.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>

#include <math.h>
#include <stdlib.h>

#include <lvgl_genode.h>

namespace Motion { struct Main; }


struct Motion::Main : Lvgl_genode::Window::Ui
{
	using Value = Genode::String<32>;

	enum { HISTORY = 100, SAMPLE_MS = 100 };

	static constexpr float G = 9.80665f;

	/* the projections: 1.5 g from the center to the edge */
	static constexpr int32_t PLOT = 480;
	static constexpr float   SCALE = (PLOT/2)/(1.5f*G);

	Genode::Env &_env;

	Genode::Attached_rom_dataspace _ttf;
	Genode::Attached_rom_dataspace _rom;

	float _v[3] { };
	bool  _valid = false;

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
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(row, gap, 0);
		return row;
	}

	static lv_color_t _color(unsigned axis)
	{
		static lv_palette_t const colors[] = {
			LV_PALETTE_RED, LV_PALETTE_GREEN, LV_PALETTE_LIGHT_BLUE };
		return lv_palette_main(colors[axis]);
	}

	/* a value with its name above, returns the value's label */
	lv_obj_t *_number(lv_obj_t *parent, char const *name, lv_color_t color)
	{
		lv_obj_t *box = _plain(parent);
		lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_t *n = lv_label_create(box);
		lv_obj_set_style_text_color(n, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(n, name);
		lv_obj_t *v = lv_label_create(box);
		lv_obj_set_style_text_color(v, color, 0);
		lv_obj_set_style_text_font(v, _value_font, 0);
		lv_label_set_text(v, "\xe2\x80\x94");
		return v;
	}

	/*
	 * A projection: crosshair, the circle of 1 g, the vector as a line from
	 * the center and a dot at its tip
	 */
	struct Plot
	{
		lv_obj_t *dot = nullptr, *line = nullptr;

		lv_point_precise_t points[2] { };
		lv_point_precise_t cross[2][2] { };

		static lv_obj_t *_line(lv_obj_t *parent, lv_point_precise_t *p,
		                       lv_color_t color, int32_t width)
		{
			lv_obj_t *line = lv_line_create(parent);
			lv_obj_set_pos(line, 0, 0);
			lv_obj_set_size(line, PLOT, PLOT);
			lv_line_set_points(line, p, 2);
			lv_obj_set_style_line_color(line, color, 0);
			lv_obj_set_style_line_width(line, width, 0);
			lv_obj_set_style_line_rounded(line, true, 0);
			return line;
		}

		void create(Main &main, lv_obj_t *parent, unsigned horizontal, unsigned vertical)
		{
			lv_obj_t *box = _plain(parent);
			lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
			lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
			lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
			                      LV_FLEX_ALIGN_CENTER);
			lv_obj_set_style_pad_row(box, 8, 0);

			lv_obj_t *label = lv_label_create(box);
			lv_obj_set_style_text_font(label, main._small_font, 0);
			lv_label_set_text_fmt(label, "#%06x %c# \xe2\x80\x93 #%06x %c#",
			                      lv_color_to_u32(_color(horizontal)) & 0xffffff,
			                      "XYZ"[horizontal],
			                      lv_color_to_u32(_color(vertical)) & 0xffffff,
			                      "XYZ"[vertical]);
			lv_label_set_recolor(label, true);

			lv_obj_t *area = _plain(box);
			lv_obj_set_size(area, PLOT, PLOT);
			lv_obj_set_style_bg_opa(area, LV_OPA_COVER, 0);
			lv_obj_set_style_bg_color(area, lv_color_hex(0x1e1e24), 0);
			lv_obj_set_style_radius(area, 16, 0);
			lv_obj_set_style_clip_corner(area, true, 0);

			int32_t const c = PLOT/2;
			cross[0][0] = { 0, c };    cross[0][1] = { PLOT, c };
			cross[1][0] = { c, 0 };    cross[1][1] = { c, PLOT };
			for (auto &p : cross)
				_line(area, p, lv_palette_darken(LV_PALETTE_GREY, 3), 2);

			int32_t const r = int32_t(G*SCALE);
			lv_obj_t *ring = _plain(area);
			lv_obj_set_size(ring, 2*r, 2*r);
			lv_obj_set_pos(ring, c - r, c - r);
			lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
			lv_obj_set_style_border_width(ring, 2, 0);
			lv_obj_set_style_border_color(ring, lv_palette_main(LV_PALETTE_GREY), 0);
			lv_obj_set_style_border_opa(ring, LV_OPA_60, 0);

			points[0] = points[1] = { c, c };
			line = _line(area, points, lv_color_white(), 6);

			dot = _plain(area);
			lv_obj_set_size(dot, 28, 28);
			lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
			lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
			lv_obj_set_style_bg_color(dot, lv_palette_main(LV_PALETTE_AMBER), 0);
			lv_obj_set_pos(dot, c - 14, c - 14);
		}

		void update(float h, float v)
		{
			auto clamp = [] (float p) { return p < 0 ? 0 : p > PLOT ? PLOT : p; };
			int32_t const c = PLOT/2;
			int32_t const x = int32_t(clamp(c + h*SCALE));
			int32_t const y = int32_t(clamp(c - v*SCALE));
			points[1] = { x, y };
			lv_line_set_points(line, points, 2);
			lv_obj_set_pos(dot, x - 14, y - 14);
		}
	};

	lv_font_t *_value_font = nullptr, *_small_font = nullptr;

	lv_obj_t *_axis[3] { }, *_magnitude = nullptr, *_pitch = nullptr,
	         *_roll = nullptr, *_status = nullptr, *_chart = nullptr;

	lv_chart_series_t *_series[3] { };

	Plot _front { }, _side { };

	static float _value(Genode::Node const &node, char const *attr)
	{
		Value const v = node.attribute_value(attr, Value());
		return v.length() > 1 ? strtof(v.string(), nullptr) : 0.0f;
	}

	void _update()
	{
		if (!_chart) return;

		lv_label_set_text(_status, _valid ? "" : "Waiting for the accelerometer\xe2\x80\xa6");
		if (!_valid) return;

		for (unsigned i = 0; i < 3; i++)
			lv_label_set_text_fmt(_axis[i], "%+.2f", double(_v[i]));

		float const x = _v[0], y = _v[1], z = _v[2];
		float const m = sqrtf(x*x + y*y + z*z);
		lv_label_set_text_fmt(_magnitude, "%.2f", double(m));

		float const deg = 180.0f/float(M_PI);
		lv_label_set_text_fmt(_pitch, "%+.0f\xc2\xb0", double(atan2f(y, z)*deg));
		lv_label_set_text_fmt(_roll,  "%+.0f\xc2\xb0", double(atan2f(-x, sqrtf(y*y + z*z))*deg));

		_front.update(x, y);
		_side .update(z, y);
	}

	/* the history: the latest values every SAMPLE_MS */
	static void _sample(lv_timer_t *t)
	{
		Main &main = *(Main *)lv_timer_get_user_data(t);
		if (!main._chart || !main._valid) return;
		for (unsigned i = 0; i < 3; i++)
			lv_chart_set_next_value(main._chart, main._series[i], int32_t(main._v[i]*10));
	}

	void _handle_motion()
	{
		if (_runtime.in_lvgl()) {
			Genode::Signal_transmitter(_motion_handler).submit();
			return;
		}
		_rom.update();
		_valid = false;
		_rom.node().with_optional_sub_node("accelerometer", [&] (Genode::Node const &a) {
			_v[0] = _value(a, "x");
			_v[1] = _value(a, "y");
			_v[2] = _value(a, "z");
			_valid = true; });

		Libc::with_libc([&] { _update(); });
		_runtime.run();
	}

	Genode::Signal_handler<Main> _motion_handler {
		_env.ep(), *this, &Main::_handle_motion };

	void create(lv_display_t &display) override
	{
		lv_font_t *text_font  = _font(48);
		lv_font_t *title_font = _font(96);
		_value_font = _font(72);
		_small_font = _font(40);

		lv_theme_t *theme = lv_theme_default_init(&display,
			lv_palette_main(LV_PALETTE_DEEP_PURPLE), lv_palette_main(LV_PALETTE_AMBER),
			true, text_font);
		lv_display_set_theme(&display, theme);

		lv_obj_t *screen = lv_display_get_screen_active(&display);
		lv_obj_set_scrollable(screen, false);

		lv_obj_t *page = _plain(screen);
		lv_obj_set_size(page, lv_pct(100), lv_pct(100));
		lv_obj_set_style_pad_all(page, 24, 0);
		lv_obj_set_style_pad_row(page, 28, 0);
		lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_scrollable(page, true);

		lv_obj_t *header = _row(page, 24);
		lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
		                      LV_FLEX_ALIGN_CENTER);
		lv_obj_t *title = lv_label_create(header);
		lv_obj_set_style_text_font(title, title_font, 0);
		lv_label_set_text(title, "Motion");
		lv_obj_t *unit = lv_label_create(header);
		lv_obj_set_style_text_color(unit, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(unit, "m/s\xc2\xb2");

		lv_obj_t *values = _row(page, 16);
		for (unsigned i = 0; i < 3; i++) {
			char const name[2] = { "XYZ"[i], 0 };
			_axis[i] = _number(values, name, _color(i));
		}
		_magnitude = _number(values, "|a|", lv_color_white());

		lv_obj_t *tilt = _row(page, 16);
		_pitch = _number(tilt, "Pitch", lv_palette_main(LV_PALETTE_AMBER));
		_roll  = _number(tilt, "Roll",  lv_palette_main(LV_PALETTE_AMBER));

		lv_obj_t *plots = _row(page, 24);
		_front.create(*this, plots, 0, 1);
		_side .create(*this, plots, 2, 1);

		lv_obj_t *history = lv_label_create(page);
		lv_obj_set_style_text_font(history, _small_font, 0);
		lv_obj_set_style_text_color(history, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(history, "Last 10 s, \xc2\xb1" "20 m/s\xc2\xb2");

		_chart = lv_chart_create(page);
		lv_obj_set_size(_chart, lv_pct(100), 520);
		lv_chart_set_type(_chart, LV_CHART_TYPE_LINE);
		lv_chart_set_point_count(_chart, HISTORY);
		lv_chart_set_axis_range(_chart, LV_CHART_AXIS_PRIMARY_Y, -200, 200);
		lv_chart_set_div_line_count(_chart, 5, 0);
		lv_chart_set_update_mode(_chart, LV_CHART_UPDATE_MODE_SHIFT);
		lv_obj_set_style_size(_chart, 0, 0, LV_PART_INDICATOR);
		lv_obj_set_style_line_width(_chart, 4, LV_PART_ITEMS);
		for (unsigned i = 0; i < 3; i++) {
			_series[i] = lv_chart_add_series(_chart, _color(i), LV_CHART_AXIS_PRIMARY_Y);
			lv_chart_set_all_values(_chart, _series[i], LV_CHART_POINT_NONE);
		}

		_status = lv_label_create(page);
		lv_obj_set_style_text_color(_status, lv_palette_main(LV_PALETTE_GREY), 0);
		lv_label_set_text(_status, "");

		lv_timer_create(_sample, SAMPLE_MS, this);

		_update();
	}

	Lvgl_genode::Runtime _runtime;
	Lvgl_genode::Window  _window;

	Main(Genode::Env &env)
	:
		_env(env), _ttf(env, "LiberationSans-Regular.ttf"), _rom(env, "motion"),
		_runtime(env), _window(env, _runtime, *this, "")
	{
		_rom.sigh(_motion_handler);

		/* a change before the signal handler was installed */
		_handle_motion();
	}

	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;
};


void Libc::Component::construct(Libc::Env &env)
{
	static Motion::Main main(env);
}
