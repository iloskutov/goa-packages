/*
 * \brief  On-screen keyboard of Fänschterli
 * \author Ivan Loskutov
 * \date   2026-11-12
 *
 * LVGL's keyboard in a window of its own, placed by the shell. Its keys go
 * into the input chain through an Event session, so they reach the focused
 * app as a hardware keyboard's would: a character as 'Press_char' of its
 * codepoint, Backspace, Enter and the arrows as key codes.
 *
 * The config lists the layouts, the first one is shown at the start ("en"
 * without any). With more than one, the key at the bottom left shows the
 * next one and switches to it:
 *
 * ! + layout en
 * ! + layout ru
 *
 * The keys are drawn in Liberation Sans (LVGL's font has no Cyrillic) from
 * the ROM "LiberationSans-Regular.ttf".
 *
 * A key is sent when the finger leaves it. While a finger is down, the GUI
 * server gives all input to the touched window, the keyboard itself, so a
 * key sent earlier, and the repetition of a held key, would not reach the
 * app.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <base/log.h>
#include <event_session/connection.h>
#include <libc/component.h>
#include <util/utf8.h>

#include <lvgl_genode.h>

namespace Faenschterli_keyboard {

	using namespace Genode;

	struct Layout;
	struct Main;
}


struct Faenschterli_keyboard::Layout
{
	using Name = String<8>;
	using Map  = char const * const [];

	char const *name, *label;

	/* LVGL's maps: rows end with "\n", the map with "" */
	char const * const *lower, * const *upper;

	/* the key at the bottom left: the label of the next layout */
	static inline char next[8] = LV_SYMBOL_KEYBOARD;

	static Map en_lower, en_upper, ru_lower, ru_upper;

	static Layout const all[2];
};


/* "1#", "abc", and "ABC" are the texts by which LVGL switches the maps */

char const * const Faenschterli_keyboard::Layout::en_lower[] {
	"1#",  "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", LV_SYMBOL_BACKSPACE, "\n",
	"ABC", "a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_NEW_LINE, "\n",
	"_", "-", "z", "x", "c", "v", "b", "n", "m", ".", ",", ":", "\n",
	next, LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, "" };

char const * const Faenschterli_keyboard::Layout::en_upper[] {
	"1#",  "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", LV_SYMBOL_BACKSPACE, "\n",
	"abc", "A", "S", "D", "F", "G", "H", "J", "K", "L", LV_SYMBOL_NEW_LINE, "\n",
	"_", "-", "Z", "X", "C", "V", "B", "N", "M", ".", ",", ":", "\n",
	next, LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, "" };

char const * const Faenschterli_keyboard::Layout::ru_lower[] {
	"1#",  "й", "ц", "у", "к", "е", "н", "г", "ш", "щ", "з", "х", LV_SYMBOL_BACKSPACE, "\n",
	"ABC", "ф", "ы", "в", "а", "п", "р", "о", "л", "д", "ж", "э", LV_SYMBOL_NEW_LINE, "\n",
	"ё", "я", "ч", "с", "м", "и", "т", "ь", "б", "ю", "ъ", "-", "\n",
	next, LV_SYMBOL_LEFT, ",", " ", ".", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, "" };

char const * const Faenschterli_keyboard::Layout::ru_upper[] {
	"1#",  "Й", "Ц", "У", "К", "Е", "Н", "Г", "Ш", "Щ", "З", "Х", LV_SYMBOL_BACKSPACE, "\n",
	"abc", "Ф", "Ы", "В", "А", "П", "Р", "О", "Л", "Д", "Ж", "Э", LV_SYMBOL_NEW_LINE, "\n",
	"Ё", "Я", "Ч", "С", "М", "И", "Т", "Ь", "Б", "Ю", "Ъ", "-", "\n",
	next, LV_SYMBOL_LEFT, ",", " ", ".", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, "" };

Faenschterli_keyboard::Layout const Faenschterli_keyboard::Layout::all[2] {
	{ "en", "EN", en_lower, en_upper },
	{ "ru", "RU", ru_lower, ru_upper } };


struct Faenschterli_keyboard::Main : Lvgl_genode::Window::Ui
{
	Env &_env;

	Event::Connection _event { _env };

	Attached_rom_dataspace _ttf { _env, "LiberationSans-Regular.ttf" };

	lv_obj_t *_keyboard = nullptr;

	/* the layouts of the config */
	Layout const *_layouts[sizeof(Layout::all)/sizeof(Layout::all[0])] { &Layout::all[0] };
	unsigned      _num_layouts = 0, _layout = 0;

	void _read_layouts(Node const &config)
	{
		config.for_each_sub_node("layout", [&] (Node const &node) {
			Layout::Name const name = node.attribute_value("name", Layout::Name());
			Layout const *layout = nullptr;
			for (Layout const &l : Layout::all)
				if (name == l.name) layout = &l;
			for (unsigned i = 0; i < _num_layouts; i++)
				if (_layouts[i] == layout) return;
			if (layout)
				_layouts[_num_layouts++] = layout;
			else
				warning("unknown layout: ", name);
		});
		_num_layouts = max(_num_layouts, 1u);
	}

	void _show_layout()
	{
		if (_num_layouts > 1)
			copy_cstring(Layout::next, _layouts[(_layout + 1) % _num_layouts]->label,
			             sizeof(Layout::next));

		_set_map(LV_KEYBOARD_MODE_TEXT_LOWER, _layouts[_layout]->lower, _lower_ctrl);
		_set_map(LV_KEYBOARD_MODE_TEXT_UPPER, _layouts[_layout]->upper, _upper_ctrl);
		lv_keyboard_set_mode(_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
	}

	/* kind and relative width of the keys, LVGL keeps the pointer */
	using Ctrl = lv_buttonmatrix_ctrl_t[64];

	Ctrl _lower_ctrl { }, _upper_ctrl { };

	void _set_map(lv_keyboard_mode_t mode, char const * const *map, Ctrl &ctrl)
	{
		auto one_of = [] (char const *text, auto... texts) {
			return (_equal(text, texts) || ...); };

		unsigned n = 0;
		for (char const * const *key = map; **key; key++) {
			if (_equal(*key, "\n"))
				continue;
			unsigned const value =
				one_of(*key, "1#", "abc", "ABC", LV_SYMBOL_OK) || *key == Layout::next
				                                     ? LV_KEYBOARD_CTRL_BUTTON_FLAGS | 3 :
				one_of(*key, LV_SYMBOL_BACKSPACE, LV_SYMBOL_NEW_LINE,
				             LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT)
				                                     ? LV_BUTTONMATRIX_CTRL_CHECKED | 3 :
				_equal(*key, " ")                    ? 9 : 2;
			ctrl[n++] = lv_buttonmatrix_ctrl_t(value);
		}
		lv_keyboard_set_map(_keyboard, mode, map, ctrl);
	}

	String<16> _pending { };   /* key of the current press */

	static bool _equal(char const *a, char const *b) { return strcmp(a, b) == 0; }

	void _send_key(Input::Keycode key)
	{
		_event.with_batch([&] (Event::Session_client::Batch &batch) {
			batch.submit(Input::Press   { key });
			batch.submit(Input::Release { key }); });
	}

	void _send_text(char const *text)
	{
		_event.with_batch([&] (Event::Session_client::Batch &batch) {
			for (Utf8_ptr utf8(text); utf8.complete(); utf8 = utf8.next()) {
				batch.submit(Input::Press_char { Input::KEY_UNKNOWN, utf8.codepoint() });
				batch.submit(Input::Release    { Input::KEY_UNKNOWN });
			} });
	}

	void _send(char const *text)
	{
		/* LVGL's own keys: the layouts and hiding are handled or ignored */
		if (_equal(text, "ABC") || _equal(text, "abc") || _equal(text, "1#")
		 || _equal(text, LV_SYMBOL_KEYBOARD) || _equal(text, LV_SYMBOL_CLOSE))
			return;

		if (_equal(text, Layout::next)) {
			_layout = (_layout + 1) % _num_layouts;
			log("keyboard: layout ", Cstring(_layouts[_layout]->name));
			_show_layout();
			return;
		}

		auto key = [&] (Input::Keycode code) {
			log("keyboard: ", Input::key_name(code));
			_send_key(code); };

		if      (_equal(text, LV_SYMBOL_BACKSPACE)) key(Input::KEY_BACKSPACE);
		else if (_equal(text, LV_SYMBOL_NEW_LINE))  key(Input::KEY_ENTER);
		else if (_equal(text, "Enter"))             key(Input::KEY_ENTER);
		else if (_equal(text, LV_SYMBOL_OK))        key(Input::KEY_ENTER);
		else if (_equal(text, LV_SYMBOL_LEFT))      key(Input::KEY_LEFT);
		else if (_equal(text, LV_SYMBOL_RIGHT))     key(Input::KEY_RIGHT);
		else {
			log("keyboard: ", Cstring(text));
			_send_text(text);
		}
	}

	/* a key pressed (or released, for LVGL's control keys) */
	static void _value_changed(lv_event_t *e)
	{
		Main     &main     = *(Main *)lv_event_get_user_data(e);
		lv_obj_t *keyboard = lv_event_get_target_obj(e);

		uint32_t const id = lv_buttonmatrix_get_selected_button(keyboard);
		if (id == LV_BUTTONMATRIX_BUTTON_NONE)
			return;

		char const *text = lv_buttonmatrix_get_button_text(keyboard, id);
		main._pending = text ? text : "";
	}

	/* the finger left the keyboard: send the key, if still on it */
	static void _released(lv_event_t *e)
	{
		Main     &main     = *(Main *)lv_event_get_user_data(e);
		lv_obj_t *keyboard = lv_event_get_target_obj(e);

		bool const on_key = lv_buttonmatrix_get_selected_button(keyboard)
		                 != LV_BUTTONMATRIX_BUTTON_NONE;

		if (on_key && main._pending.length() > 1)
			main._send(main._pending.string());

		main._pending = String<16>();
	}

	void create(lv_display_t &display) override
	{
		/* LVGL's symbols (Backspace, arrows) are in its own font only */
		lv_font_t *font = lv_tiny_ttf_create_data(_ttf.local_addr<void>(), _ttf.size(), 40);
		font->fallback = &lv_font_montserrat_32;

		lv_theme_t *theme = lv_theme_default_init(&display,
			lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_TEAL),
			true, font);
		lv_display_set_theme(&display, theme);

		lv_obj_t *screen = lv_display_get_screen_active(&display);
		lv_obj_set_scrollable(screen, false);

		_keyboard = lv_keyboard_create(screen);
		lv_obj_set_size(_keyboard, lv_pct(100), lv_pct(100));
		lv_obj_align(_keyboard, LV_ALIGN_TOP_LEFT, 0, 0);
		_read_layouts(Attached_rom_dataspace(_env, "config").node());
		_show_layout();

		/* the theme's gaps, scaled for 400 dpi, leave the keys too narrow */
		lv_obj_set_style_pad_all(_keyboard, 8, 0);
		lv_obj_set_style_pad_row(_keyboard, 10, 0);
		lv_obj_set_style_pad_column(_keyboard, 10, 0);

		/*
		 * Ours before LVGL's own handler, which switches the layout ("1#",
		 * "abc", "ABC"): the key's text is read before the switch, not the
		 * text at the same place of the new layout (a "1" sent with "1#")
		 */
		lv_obj_remove_event_cb(_keyboard, lv_keyboard_def_event_cb);
		lv_obj_add_event_cb(_keyboard, _value_changed, LV_EVENT_VALUE_CHANGED, this);
		lv_obj_add_event_cb(_keyboard, lv_keyboard_def_event_cb, LV_EVENT_VALUE_CHANGED, nullptr);
		lv_obj_add_event_cb(_keyboard, _released,      LV_EVENT_RELEASED,      this);
	}

	Lvgl_genode::Runtime _runtime;
	Lvgl_genode::Window  _window;

	Main(Env &env)
	:
		_env(env), _runtime(env), _window(env, _runtime, *this, "")
	{ }

	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;
};


void Libc::Component::construct(Libc::Env &env)
{
	static Faenschterli_keyboard::Main main(env);
}
