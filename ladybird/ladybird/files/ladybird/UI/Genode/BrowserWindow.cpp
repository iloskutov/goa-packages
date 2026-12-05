/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The window of the browser on Genode: a GUI session that LVGL draws, from top to bottom the tabs, the toolbar (back,
// forward, reload, the location, the zoom, the menu), and the page of the active tab (GenodeWebView.cpp paints it).
// Over the page are the find bar, the address of a hovered link, tooltips, the suggestions of the location, and the
// menus and dialogs. It runs on a thread of its own, which waits for the signals of the GUI session, its timer, the
// clipboard, and the tabs. The entrypoint stays the libc's, which serves the threads of Ladybird blocked in the libc.
//
// The input over the page goes to the page, other input to LVGL. While a menu or dialog is open, all input goes to it.
// Keys go to the field that has the focus (the location, the find bar's), else to the page. Keys of the browser:
//
//   Ctrl+L, F6         the location         Ctrl+T, Ctrl+W     new tab, close tab
//   Ctrl+Tab, Ctrl+1-9 switch tabs          Ctrl+F, F3         find in the page
//   Ctrl+Plus/Minus/0  zoom                 Ctrl+U             the page's source
//   Alt+Left/Right     back, forward        F5, Ctrl+R         reload
//   Alt+Home           the home page
//   Ctrl+C/X/V/A       copy, cut, paste, select all (in the page)
//
// The home page is '<ui home="...">', else the new tab page of Ladybird's settings.
//
// With '<ui clipboard="yes">', what the browser copies is reported as "clipboard", and the ROM "clipboard" is what it
// pastes. With '<ui pointer_shapes="yes">', the pointer's shape over the page is reported as "shape" (for the pointer
// component).

#include <base/attached_dataspace.h>
#include <base/attached_rom_dataspace.h>
#include <base/env.h>
#include <dataspace/client.h>
#include <rom_session/connection.h>
#include <base/log.h>
#include <gui_session/connection.h>
#include <input/event.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <report_session/connection.h>
#include <timer_session/connection.h>
#include <util/reconstructible.h>

#include <lvgl/lvgl.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "Bridge.h"
#include "BrowserWindow.h"

using namespace Genode;
using LadybirdGenode::Action;
using LadybirdGenode::Cursor;
using LadybirdGenode::DialogKind;
using LadybirdGenode::FAVICON_SIZE;

// LVGL marks the generic flag functions as deprecated in favour of setters per flag
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

namespace {

// Web::UIEvents::MouseButton and KeyModifier, see Bridge.h
enum : unsigned { BUTTON_PRIMARY = 1, BUTTON_SECONDARY = 2, BUTTON_MIDDLE = 4 };
enum : unsigned { MOD_ALT = 1, MOD_CTRL = 2, MOD_SHIFT = 4, MOD_SUPER = 8 };

// The report of a pointer shape, as os/include/pointer/shape_report.h has it (not part of the os API)
struct Shape_report {
    enum { MAX_WIDTH = 100, MAX_HEIGHT = 100 };
    bool visible;
    unsigned int x_hot, y_hot, width, height;
    unsigned char shape[MAX_WIDTH * MAX_HEIGHT * 4];
};

// The shapes over the page besides the arrow, '#' black, 'o' white
char const* const HAND_SHAPE[] = {
    "     ##          ",
    "    #oo#         ",
    "    #oo#         ",
    "    #oo#         ",
    "    #oo###       ",
    "    #oo#oo###    ",
    "    #oo#oo#oo##  ",
    " ## #oo#oo#oo#o# ",
    "#oo##oooooooo#o# ",
    "#ooo#oooooooooo# ",
    " #oooooooooooooo#",
    "  #ooooooooooooo#",
    "  #oooooooooooo# ",
    "   #ooooooooooo# ",
    "   #oooooooooo#  ",
    "    #ooooooooo#  ",
    "    #ooooooooo#  ",
    "    ###########  ",
};
char const* const IBEAM_SHAPE[] = {
    "ooo ooo", "o##o##o", "ooo#ooo", "  o#o  ", "  o#o  ", "  o#o  ", "  o#o  ", "  o#o  ", "  o#o  ",
    "  o#o  ", "  o#o  ", "  o#o  ", "  o#o  ", "  o#o  ", "ooo#ooo", "o##o##o", "ooo ooo",
};

uint32_t lvgl_tick()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return uint32_t(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

void lvgl_log(lv_log_level_t, char const* msg)
{
    size_t len = ::strlen(msg);
    while (len && (msg[len - 1] == '\n' || msg[len - 1] == '\r'))
        len--;
    if (::strncmp(msg, "sysmon:", 7))
        log("lvgl: ", Cstring(msg, len));
}

// LVGL's key of a key: a control key as LVGL's code, a character as its UTF-8 in the bytes of the value
uint32_t lvgl_key(Input::Keycode key, Codepoint c)
{
    switch (key) {
    case Input::KEY_BACKSPACE: return LV_KEY_BACKSPACE;
    case Input::KEY_DELETE: return LV_KEY_DEL;
    case Input::KEY_ENTER:
    case Input::KEY_KPENTER: return LV_KEY_ENTER;
    case Input::KEY_ESC: return LV_KEY_ESC;
    case Input::KEY_HOME: return LV_KEY_HOME;
    case Input::KEY_END: return LV_KEY_END;
    case Input::KEY_LEFT: return LV_KEY_LEFT;
    case Input::KEY_RIGHT: return LV_KEY_RIGHT;
    case Input::KEY_UP: return LV_KEY_UP;
    case Input::KEY_DOWN: return LV_KEY_DOWN;
    default: break;
    }
    if (!c.valid() || c.value < 0x20)
        return 0;

    char utf8[4] {};
    unsigned len = 0;
    uint32_t const v = c.value;
    if (v < 0x80) {
        utf8[len++] = char(v);
    } else if (v < 0x800) {
        utf8[len++] = char(0xc0 | (v >> 6));
        utf8[len++] = char(0x80 | (v & 0x3f));
    } else if (v < 0x10000) {
        utf8[len++] = char(0xe0 | (v >> 12));
        utf8[len++] = char(0x80 | ((v >> 6) & 0x3f));
        utf8[len++] = char(0x80 | (v & 0x3f));
    } else {
        utf8[len++] = char(0xf0 | (v >> 18));
        utf8[len++] = char(0x80 | ((v >> 12) & 0x3f));
        utf8[len++] = char(0x80 | ((v >> 6) & 0x3f));
        utf8[len++] = char(0x80 | (v & 0x3f));
    }
    uint32_t value = 0;
    ::memcpy(&value, utf8, len);
    return value;
}

struct Locker {
    pthread_mutex_t& mutex;
    explicit Locker(pthread_mutex_t& m)
        : mutex(m)
    {
        pthread_mutex_lock(&mutex);
    }
    ~Locker() { pthread_mutex_unlock(&mutex); }
};

bool contains_ignoring_case(char const* text, char const* part)
{
    size_t const n = ::strlen(part);
    for (; *text; text++)
        if (!::strncasecmp(text, part, n))
            return true;
    return false;
}

void copy_cstring(char* destination, size_t size, char const* source)
{
    ::strncpy(destination, source ? source : "", size - 1);
    destination[size - 1] = 0;
}

}

class Browser_window final : public LadybirdGenode::Ui {
private:
    using Area = Gui::Area;
    using UiEvent = LadybirdGenode::UiEvent;
    using SelectItem = LadybirdGenode::SelectItem;
    using ContextMenu = LadybirdGenode::ContextMenu;

    // what the menus and dialogs do, the user data of their items
    enum Command : unsigned {
        CMD_NONE,
        CMD_NEW_TAB,
        CMD_CLOSE_TAB,
        CMD_FIND,
        CMD_BACK,
        CMD_FORWARD,
        CMD_RELOAD,
        CMD_HOME,
        CMD_ZOOM_IN,
        CMD_ZOOM_OUT,
        CMD_ZOOM_RESET,
        CMD_VIEW_SOURCE,
        CMD_SETTINGS,
        CMD_ABOUT,
        CMD_CUT,
        CMD_COPY,
        CMD_PASTE,
        CMD_SELECT_ALL,
        CMD_OPEN_LINK,
        CMD_COPY_LINK,
        CMD_OPEN_IMAGE,
        CMD_COPY_IMAGE,
        CMD_OK,
        CMD_CANCEL,
        CMD_SELECT = 0x10000, // plus the index of the item
        CMD_COLOR = 0x20000,  // plus the color
    };

    // a tab as the window shows it
    struct Tab {
        unsigned id { 0 };
        String<128> title { "New Tab" };
        String<2048> url {};
        bool loading { false }, can_go_back { false }, can_go_forward { false };
        int zoom { 100 };
        bool has_icon { false };
        uint32_t icon[FAVICON_SIZE * FAVICON_SIZE] {};
    };
    static constexpr unsigned MAX_TABS = 48;

    // the addresses of this session, the suggestions of the location
    struct Visit {
        String<1024> url {};
        String<128> title {};
    };
    static constexpr unsigned MAX_VISITS = 64, MAX_SUGGESTIONS = 6;

    enum class Popup { NONE, MENU, DIALOG, SELECT, COLOR, DATE, FILES, NOTICE };
    enum class Focus { PAGE, LOCATION, FIND };

    Env& _env;
    Timer::Connection _timer { _env };
    Gui::Connection _gui { _env, "ladybird" };

    unsigned _toolbar_height { 48 };
    unsigned _tab_height { 36 };
    unsigned _font_size { 18 };
    // back, forward, reload, and home in the app menu instead of the toolbar, e.g. for the narrow screen of a phone
    bool _navigation_in_menu { false };
    bool _verbose { false };

    Area _size {};
    unsigned _top() const { return _tab_height + _toolbar_height; }

    Constructible<Attached_dataspace> _fb {};
    Constructible<Gui::Top_level_view> _view {};

    // the page of the active tab, which LVGL draws, written by the Hub's thread
    pthread_mutex_t _page_mutex = PTHREAD_MUTEX_INITIALIZER;
    uint32_t* _page_buf { nullptr };
    unsigned _page_w { 0 }, _page_h { 0 };
    lv_image_dsc_t _page_dsc {};
    bool _frame_pending { false };

    // LVGL
    lv_display_t* _display { nullptr };
    lv_indev_t* _pointer { nullptr };
    lv_indev_t* _keypad { nullptr };
    lv_group_t* _group { nullptr };       // the fields of the window
    lv_group_t* _popup_group { nullptr }; // the items and fields of a menu or dialog
    lv_font_t* _font { nullptr };
    lv_obj_t* _tabbar { nullptr };
    lv_obj_t* _toolbar { nullptr };
    lv_obj_t* _back { nullptr };
    lv_obj_t* _forward { nullptr };
    lv_obj_t* _reload { nullptr };
    lv_obj_t* _home { nullptr };
    String<1024> _home_page {};
    lv_obj_t* _location { nullptr };
    lv_obj_t* _zoom { nullptr };
    lv_obj_t* _menu { nullptr };
    lv_obj_t* _page { nullptr };
    lv_obj_t* _status { nullptr };
    lv_obj_t* _tooltip { nullptr };
    lv_obj_t* _findbar { nullptr };
    lv_obj_t* _find_field { nullptr };
    lv_obj_t* _find_result { nullptr };
    lv_obj_t* _suggest { nullptr };
    Focus _focus { Focus::PAGE };

    // a menu or dialog, over everything
    Popup _popup { Popup::NONE };
    lv_obj_t* _backdrop { nullptr };
    lv_obj_t* _popup_field { nullptr };
    DialogKind _dialog_kind { DialogKind::Alert };
    SelectItem* _select_items { nullptr };
    unsigned _select_count { 0 };

    // the signals the window's thread waits for
    Signal_receiver _receiver {};
    Signal_context _mode_context {}, _input_context {}, _state_context {}, _timer_context {}, _clipboard_context {};
    Signal_context_capability _state_cap {};
    int _argc { 0 };
    char** _argv { nullptr };
    bool _browser_started { false };

    // the pointer
    int _x { 0 }, _y { 0 };
    unsigned _buttons { 0 };
    bool _press_in_lvgl { false };
    bool _touch { false };
    bool _lvgl_pressed { false }, _lvgl_unread { false };

    // A touch of the page, as on a phone: a drag scrolls the page, a touch that does not move clicks
    enum class Touch_gesture {
        NONE,
        PENDING, // the finger is down and has not moved yet
        SCROLLING,
    };
    static constexpr int TOUCH_SLOP = 24; // how far the finger moves before the touch is a drag
    Touch_gesture _gesture { Touch_gesture::NONE };
    int _touch_x { 0 }, _touch_y { 0 };

    // the keys
    unsigned _modifiers { 0 };
    struct Key {
        uint32_t key;
        bool pressed;
    };
    static constexpr unsigned KEYS = 64;
    Key _keys[KEYS] {};
    unsigned _keys_head { 0 }, _keys_tail { 0 };
    uint32_t _last_key { 0 };
    Input::Keycode _last_code { Input::KEY_UNKNOWN };
    // the key of a keyboard that is held, whose repetitions come as presses of KEY_UNKNOWN with its character
    Input::Keycode _held_key { Input::KEY_UNKNOWN };
    bool _key_down { false }; // the last key went to LVGL and is held

    // the clipboard and the pointer's shapes of Genode, if configured
    Constructible<Expanding_reporter> _clipboard_reporter {};
    Constructible<Rom_connection> _clipboard_rom {};
    Constructible<Attached_dataspace> _clipboard_ds {};
    String<2048> _clipboard {};
    Constructible<Report::Connection> _shape_report {};
    Constructible<Attached_dataspace> _shape_ds {};
    Cursor _reported_shape { Cursor::Arrow };

    // what the tabs tell, on the Hub's thread, for the window's thread
    pthread_mutex_t _state_mutex = PTHREAD_MUTEX_INITIALIZER;
    Tab _tabs[MAX_TABS] {};
    unsigned _num_tabs { 0 };
    unsigned _active_id { 0 };
    bool _tabs_changed { false };
    String<2048> _link {};
    String<1024> _tip {};
    bool _hints_changed { false };
    Cursor _page_cursor { Cursor::Arrow };
    unsigned _find_current { 0 };
    int _find_total { 0 };
    bool _find_changed { false };
    String<2048> _copied {};
    bool _copied_changed { false };
    // the menu or dialog a tab asks for
    Popup _request { Popup::NONE };
    DialogKind _request_dialog { DialogKind::Alert };
    String<2048> _request_text {};
    String<1024> _request_default {};
    int _request_x { 0 }, _request_y { 0 }, _request_width { 0 };
    SelectItem* _request_items { nullptr };
    unsigned _request_count { 0 };
    uint32_t _request_color { 0 };
    bool _request_multiple { false };
    ContextMenu _request_menu {};

    // the copy of the window's thread
    Tab _shown[MAX_TABS] {};
    lv_image_dsc_t _icons[MAX_TABS] {};
    unsigned _num_shown { 0 };
    unsigned _shown_active { 0 };
    Visit _visits[MAX_VISITS] {};
    unsigned _num_visits { 0 };
    char const* _suggestions[MAX_SUGGESTIONS] {};
    unsigned _num_suggestions { 0 };
    int _suggestion { -1 };
    ContextMenu _menu_request {};


    void _post(UiEvent const& event) { LadybirdGenode::post_ui_event(event); }

    void _post_simple(UiEvent::Type type, unsigned tab = 0)
    {
        UiEvent event {};
        event.type = type;
        event.tab = tab;
        _post(event);
    }

    void _post_action(Action action)
    {
        UiEvent event {};
        event.type = UiEvent::Type::DoAction;
        event.action = action;
        _post(event);
    }

    void _post_text(UiEvent::Type type, char const* text)
    {
        UiEvent event {};
        event.type = type;
        copy_cstring(event.text, sizeof(event.text), text);
        _post(event);
    }

    void _post_pointer(UiEvent::Type type, unsigned button = 0)
    {
        UiEvent event {};
        event.type = type;
        event.x = _x;
        event.y = _y - int(_top());
        event.button = button;
        event.buttons = _buttons;
        event.modifiers = _modifiers;
        _post(event);
    }

    // a finger on the page moved: once past the slop, the page scrolls with it
    void _touch_move(int x, int y)
    {
        if (_gesture == Touch_gesture::PENDING) {
            auto const within = [](int d) { return d >= -TOUCH_SLOP && d <= TOUCH_SLOP; };
            if (within(x - _touch_x) && within(y - _touch_y))
                return;
            _gesture = Touch_gesture::SCROLLING;
        }
        UiEvent event {};
        event.type = UiEvent::Type::Wheel;
        event.x = x;
        event.y = y - int(_top());
        event.modifiers = _modifiers;
        // the content follows the finger: moving it up scrolls down
        event.wheel_x = _x - x;
        event.wheel_y = _y - y;
        _x = x;
        _y = y;
        if (event.wheel_x || event.wheel_y)
            _post(event);
    }

    // a touch of the page that did not move: a click where it touched
    void _tap()
    {
        _x = _touch_x;
        _y = _touch_y;
        _post_pointer(UiEvent::Type::MouseMove);
        _buttons |= BUTTON_PRIMARY;
        _post_pointer(UiEvent::Type::MouseDown, BUTTON_PRIMARY);
        _buttons &= ~BUTTON_PRIMARY;
        _post_pointer(UiEvent::Type::MouseUp, BUTTON_PRIMARY);
    }

    Tab const* _active() const
    {
        for (unsigned i = 0; i < _num_shown; i++)
            if (_shown[i].id == _shown_active)
                return &_shown[i];
        return nullptr;
    }

    int _active_index() const
    {
        for (unsigned i = 0; i < _num_shown; i++)
            if (_shown[i].id == _shown_active)
                return int(i);
        return -1;
    }

    // on the Hub's thread, with the state's mutex
    Tab* _tab(unsigned id)
    {
        for (unsigned i = 0; i < _num_tabs; i++)
            if (_tabs[i].id == id)
                return &_tabs[i];
        return nullptr;
    }

    /*
     * LVGL
     */

    void _run_lvgl()
    {
        uint32_t next_ms;
        {
            // the page's pixels stay as they are while LVGL draws them
            Locker locker(_page_mutex);
            next_ms = lv_timer_handler();
        }
        if (next_ms != LV_NO_TIMER_READY)
            _timer.trigger_once(1000 * uint64_t(next_ms ? next_ms : 1));
    }

    // LVGL draws into the framebuffer itself (direct mode)
    static void _flush(lv_display_t* display, lv_area_t const* area, uint8_t*)
    {
        auto& w = *static_cast<Browser_window*>(lv_display_get_user_data(display));
        w._gui.framebuffer.refresh(Gui::Rect { Gui::Point { area->x1, area->y1 },
            Area { unsigned(area->x2 - area->x1 + 1), unsigned(area->y2 - area->y1 + 1) } });
        lv_display_flush_ready(display);
    }

    static void _read_pointer(lv_indev_t* indev, lv_indev_data_t* data)
    {
        auto& w = *static_cast<Browser_window*>(lv_indev_get_user_data(indev));
        data->point.x = w._x;
        data->point.y = w._y;
        bool const pressed = w._lvgl_pressed || w._lvgl_unread;
        data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        w._lvgl_unread = false;
    }

    static void _read_keypad(lv_indev_t* indev, lv_indev_data_t* data)
    {
        auto& w = *static_cast<Browser_window*>(lv_indev_get_user_data(indev));
        if (w._keys_tail == w._keys_head) {
            data->key = w._last_key;
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        Key const key = w._keys[w._keys_tail];
        w._keys_tail = (w._keys_tail + 1) % KEYS;
        data->key = key.key;
        data->state = key.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        data->continue_reading = (w._keys_tail != w._keys_head);
    }

    void _push_key(uint32_t key, bool pressed)
    {
        unsigned const next = (_keys_head + 1) % KEYS;
        if (next == _keys_tail)
            return;
        _keys[_keys_head] = { key, pressed };
        _keys_head = next;
    }

    // a key for LVGL, pressed until its key is released
    void _press_lvgl_key(uint32_t lv_key, Input::Keycode code)
    {
        if (_key_down)
            _push_key(_last_key, false);
        _last_key = lv_key;
        _last_code = code;
        _key_down = true;
        _push_key(lv_key, true);
    }

    void _hide(lv_obj_t* obj, bool hide)
    {
        if (hide)
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }

    static bool _visible(lv_obj_t* obj) { return obj && !lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN); }

    bool _under_pointer(lv_obj_t* obj) const
    {
        if (!_visible(obj))
            return false;
        lv_area_t area;
        lv_obj_get_coords(obj, &area);
        return _x >= area.x1 && _x <= area.x2 && _y >= area.y1 && _y <= area.y2;
    }

    // whether the pointer is over what LVGL handles
    bool _over_lvgl() const
    {
        return _popup != Popup::NONE || _y < int(_top()) || _under_pointer(_findbar) || _under_pointer(_suggest);
    }

    void _set_font(lv_obj_t* obj)
    {
        if (_font)
            lv_obj_set_style_text_font(obj, _font, 0);
    }

    lv_obj_t* _label(lv_obj_t* parent, char const* text)
    {
        lv_obj_t* label = lv_label_create(parent);
        _set_font(label);
        lv_label_set_text(label, text);
        return label;
    }

    // a plain container, without the theme's padding
    lv_obj_t* _plain(lv_obj_t* parent)
    {
        lv_obj_t* obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
        return obj;
    }

    // a box with a border, for menus, dialogs and bars over the page
    lv_obj_t* _box(lv_obj_t* parent)
    {
        lv_obj_t* box = _plain(parent);
        lv_obj_set_style_bg_color(box, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(0xa0a0a8), 0);
        lv_obj_set_style_border_width(box, 1, 0);
        lv_obj_set_style_radius(box, 6, 0);
        lv_obj_set_style_pad_all(box, 6, 0);
        lv_obj_set_style_pad_row(box, 2, 0);
        lv_obj_set_style_pad_column(box, 6, 0);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        return box;
    }

    // a line of a menu or list, which runs its command when clicked
    lv_obj_t* _item(lv_obj_t* parent, char const* text, unsigned command, bool enabled = true, bool chosen = false)
    {
        lv_obj_t* item = _plain(parent);
        lv_obj_set_width(item, LV_PCT(100));
        lv_obj_set_height(item, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(item, 10, 0);
        lv_obj_set_style_pad_ver(item, 5, 0);
        lv_obj_set_style_radius(item, 4, 0);
        lv_obj_set_style_bg_color(item, lv_color_hex(chosen ? 0xc8d8f0 : 0xdde6f5), 0);
        lv_obj_set_style_bg_opa(item, chosen ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_style_selector_t const states[] = { LV_STATE_PRESSED, LV_STATE_FOCUSED, LV_STATE_HOVERED };
        for (lv_style_selector_t state : states) {
            lv_obj_set_style_bg_color(item, lv_color_hex(0xb8cdf0), state);
            lv_obj_set_style_bg_opa(item, LV_OPA_COVER, state);
        }
        lv_obj_t* label = _label(item, text);
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(label, LV_PCT(100));
        lv_obj_set_user_data(item, reinterpret_cast<void*>(uintptr_t(command)));
        if (enabled) {
            lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(item, _on_command, LV_EVENT_CLICKED, this);
            if (_popup_group && _popup != Popup::NONE)
                lv_group_add_obj(_popup_group, item);
        } else {
            lv_obj_remove_flag(item, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_text_color(label, lv_color_hex(0x909098), 0);
        }
        return item;
    }

    void _separator(lv_obj_t* parent)
    {
        lv_obj_t* line = _plain(parent);
        lv_obj_set_size(line, LV_PCT(100), 1);
        lv_obj_set_style_bg_color(line, lv_color_hex(0xd0d0d8), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    }

    lv_obj_t* _text_button(lv_obj_t* parent, char const* text, unsigned command)
    {
        lv_obj_t* button = lv_button_create(parent);
        lv_obj_set_style_pad_hor(button, 14, 0);
        lv_obj_set_style_pad_ver(button, 6, 0);
        lv_obj_set_style_shadow_width(button, 0, 0);
        _label(button, text);
        lv_obj_set_user_data(button, reinterpret_cast<void*>(uintptr_t(command)));
        lv_obj_add_event_cb(button, _on_command, LV_EVENT_CLICKED, this);
        lv_group_remove_obj(button);
        return button;
    }

    lv_obj_t* _field(lv_obj_t* parent, char const* text, char const* placeholder)
    {
        lv_obj_t* field = lv_textarea_create(parent);
        lv_textarea_set_one_line(field, true);
        _set_font(field);
        lv_obj_set_style_pad_ver(field, 4, 0);
        lv_obj_set_style_pad_hor(field, 6, 0);
        lv_obj_set_height(field, LV_SIZE_CONTENT);
        lv_textarea_set_placeholder_text(field, placeholder);
        lv_textarea_set_text(field, text);
        lv_group_remove_obj(field);
        return field;
    }

    lv_obj_t* _symbol_button(lv_obj_t* parent, char const* symbol, int size)
    {
        lv_obj_t* button = lv_button_create(parent);
        lv_obj_set_size(button, size, size);
        lv_obj_set_style_pad_all(button, 0, 0);
        lv_obj_set_style_shadow_width(button, 0, 0);
        lv_obj_t* label = lv_label_create(button);
        lv_label_set_text(label, symbol);
        lv_obj_center(label);
        lv_obj_add_event_cb(button, _on_button, LV_EVENT_CLICKED, this);
        lv_group_remove_obj(button);
        return button;
    }

    /*
     * What the user does in LVGL
     */

    static void _on_button(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
        if (target == w._back)
            w._post_simple(UiEvent::Type::Back);
        else if (target == w._forward)
            w._post_simple(UiEvent::Type::Forward);
        else if (target == w._reload)
            w._post_simple(UiEvent::Type::Reload);
        else if (target == w._home)
            w._go_home();
        else if (target == w._zoom)
            w._post_action(Action::ZoomReset);
        else if (target == w._menu)
            w._open_app_menu();
    }

    static void _on_command(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
        w._command(unsigned(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target))));
    }

    static void _on_tab(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
        unsigned const id = unsigned(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
        if (id)
            w._post_simple(UiEvent::Type::ActivateTab, id);
        else
            w._new_tab();
    }

    static void _on_close_tab(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
        w._post_simple(UiEvent::Type::CloseTab, unsigned(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target))));
    }

    static void _on_suggestion(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
        unsigned const i = unsigned(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
        if (i < w._num_suggestions)
            w._load(w._suggestions[i]);
    }

    static void _on_location(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        switch (lv_event_get_code(e)) {
        case LV_EVENT_READY:
            w._load(w._suggestion >= 0 ? w._suggestions[w._suggestion] : lv_textarea_get_text(w._location));
            break;
        case LV_EVENT_CANCEL:
            w._set_focus(Focus::PAGE);
            break;
        case LV_EVENT_VALUE_CHANGED:
            if (w._focus == Focus::LOCATION)
                w._update_suggestions();
            break;
        default:
            break;
        }
    }

    static void _on_find(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
        if (target == w._find_field) {
            if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED)
                w._post_text(UiEvent::Type::Find, lv_textarea_get_text(w._find_field));
            else if (lv_event_get_code(e) == LV_EVENT_READY)
                w._post_simple(UiEvent::Type::FindNext);
            return;
        }
        switch (unsigned(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)))) {
        case 1: w._post_simple(UiEvent::Type::FindPrevious); break;
        case 2: w._post_simple(UiEvent::Type::FindNext); break;
        default: w._close_find(); break;
        }
    }

    static void _on_popup_field(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        if (lv_event_get_code(e) == LV_EVENT_READY)
            w._close_popup(true);
    }

    static void _on_backdrop(lv_event_t* e)
    {
        auto& w = *static_cast<Browser_window*>(lv_event_get_user_data(e));
        if (lv_event_get_target(e) == w._backdrop)
            w._close_popup(false);
    }

    void _load(char const* text)
    {
        _post_text(UiEvent::Type::Load, text);
        log("ladybird: open \"", Cstring(text), "\"");
        _set_focus(Focus::PAGE);
    }

    void _go_home()
    {
        _post_text(UiEvent::Type::Home, _home_page.string());
        _set_focus(Focus::PAGE);
    }

    void _new_tab()
    {
        _post_text(UiEvent::Type::NewTab, "");
        _set_focus(Focus::LOCATION);
        lv_textarea_set_text(_location, "");
    }

    void _command(unsigned command)
    {
        if (command >= CMD_SELECT && command < CMD_COLOR) {
            unsigned const index = command - CMD_SELECT;
            if (index < _select_count) {
                UiEvent event {};
                event.type = UiEvent::Type::SelectClosed;
                event.accepted = true;
                event.item = _select_items[index].id;
                _post(event);
                _close_popup_silently();
            }
            return;
        }
        if (command >= CMD_COLOR) {
            if (_popup_field) {
                char hex[16];
                snprintf(hex, sizeof(hex), "#%06x", command - CMD_COLOR);
                lv_textarea_set_text(_popup_field, hex);
            }
            return;
        }
        if (command == CMD_OK || command == CMD_CANCEL) {
            _close_popup(command == CMD_OK);
            return;
        }

        // a menu's item
        _close_popup(false);
        unsigned const active = _active() ? _active()->id : 0;
        switch (command) {
        case CMD_NEW_TAB: _new_tab(); break;
        case CMD_CLOSE_TAB: _post_simple(UiEvent::Type::CloseTab, active); break;
        case CMD_FIND: _open_find(); break;
        case CMD_BACK: _post_simple(UiEvent::Type::Back); break;
        case CMD_FORWARD: _post_simple(UiEvent::Type::Forward); break;
        case CMD_RELOAD: _post_simple(UiEvent::Type::Reload); break;
        case CMD_HOME: _go_home(); break;
        case CMD_ZOOM_IN: _post_action(Action::ZoomIn); break;
        case CMD_ZOOM_OUT: _post_action(Action::ZoomOut); break;
        case CMD_ZOOM_RESET: _post_action(Action::ZoomReset); break;
        case CMD_VIEW_SOURCE: _post_action(Action::ViewSource); break;
        case CMD_SETTINGS: _post_action(Action::OpenSettings); break;
        case CMD_ABOUT: _post_action(Action::OpenAbout); break;
        case CMD_CUT: _post_action(Action::Cut); break;
        case CMD_COPY: _post_action(Action::Copy); break;
        case CMD_PASTE: _post_action(Action::Paste); break;
        case CMD_SELECT_ALL: _post_action(Action::SelectAll); break;
        case CMD_OPEN_LINK: _post_action(Action::OpenLinkInNewTab); break;
        case CMD_COPY_LINK: _post_action(Action::CopyLink); break;
        case CMD_OPEN_IMAGE: _post_action(Action::OpenImageInNewTab); break;
        case CMD_COPY_IMAGE: _post_action(Action::CopyImageAddress); break;
        default: break;
        }
    }

    /*
     * The focus of the keys
     */

    void _set_focus(Focus focus)
    {
        if (_focus == Focus::LOCATION && focus != Focus::LOCATION) {
            lv_obj_remove_state(_location, LV_STATE_FOCUSED);
            if (Tab const* tab = _active())
                lv_textarea_set_text(_location, tab->url.string());
            _hide(_suggest, true);
            _num_suggestions = 0;
        }
        if (_focus == Focus::FIND && focus != Focus::FIND)
            lv_obj_remove_state(_find_field, LV_STATE_FOCUSED);

        _focus = focus;
        if (focus == Focus::LOCATION) {
            lv_group_focus_obj(_location);
            lv_obj_add_state(_location, LV_STATE_FOCUSED);
            lv_textarea_set_cursor_pos(_location, LV_TEXTAREA_CURSOR_LAST);
            _suggestion = -1;
        } else if (focus == Focus::FIND) {
            lv_group_focus_obj(_find_field);
            lv_obj_add_state(_find_field, LV_STATE_FOCUSED);
            lv_textarea_set_cursor_pos(_find_field, LV_TEXTAREA_CURSOR_LAST);
        }
    }

    // A press on the location starts editing it, for a new address (Escape brings back the current one). It is
    // decided here, not when LVGL sees the click, as the keys that follow at once go where it says.
    void _focus_by_press()
    {
        if (_under_pointer(_location)) {
            if (_focus != Focus::LOCATION) {
                lv_textarea_set_text(_location, "");
                _set_focus(Focus::LOCATION);
            }
        } else if (_under_pointer(_find_field)) {
            _set_focus(Focus::FIND);
        } else if (!_under_pointer(_suggest)) {
            _set_focus(Focus::PAGE);
        }
    }

    /*
     * The suggestions of the location: the addresses of this session that contain what is typed
     */

    void _remember_visit(char const* url, char const* title)
    {
        if (!*url || !::strncmp(url, "about:", 6))
            return;
        unsigned found = _num_visits;
        for (unsigned i = 0; i < _num_visits; i++)
            if (_visits[i].url == url)
                found = i;
        if (found == _num_visits) {
            if (_num_visits < MAX_VISITS)
                _num_visits++;
            found = _num_visits - 1;
        }
        // to the front
        for (unsigned i = found; i > 0; i--)
            _visits[i] = _visits[i - 1];
        _visits[0].url = url;
        _visits[0].title = title;
    }

    void _update_suggestions()
    {
        char const* text = lv_textarea_get_text(_location);
        _num_suggestions = 0;
        _suggestion = -1;
        if (*text) {
            for (unsigned i = 0; i < _num_visits && _num_suggestions < MAX_SUGGESTIONS; i++)
                if (contains_ignoring_case(_visits[i].url.string(), text) || contains_ignoring_case(_visits[i].title.string(), text))
                    _suggestions[_num_suggestions++] = _visits[i].url.string();
        }
        _show_suggestions();
    }

    void _show_suggestions()
    {
        lv_obj_clean(_suggest);
        _hide(_suggest, !_num_suggestions);
        if (!_num_suggestions)
            return;
        lv_area_t area;
        lv_obj_get_coords(_location, &area);
        lv_obj_set_pos(_suggest, area.x1, int32_t(_top()) - 2);
        lv_obj_set_width(_suggest, area.x2 - area.x1 + 1);
        for (unsigned i = 0; i < _num_suggestions; i++) {
            char line[1300];
            String<128> title {};
            for (unsigned v = 0; v < _num_visits; v++)
                if (_visits[v].url == _suggestions[i])
                    title = _visits[v].title;
            snprintf(line, sizeof(line), "%s%s%s", _suggestions[i], title.length() > 1 ? "  -  " : "", title.string());
            lv_obj_t* item = _item(_suggest, line, CMD_NONE, true, int(i) == _suggestion);
            lv_obj_remove_event_cb(item, _on_command);
            lv_obj_set_user_data(item, reinterpret_cast<void*>(uintptr_t(i)));
            lv_obj_add_event_cb(item, _on_suggestion, LV_EVENT_CLICKED, this);
        }
    }

    /*
     * The find bar
     */

    void _open_find()
    {
        _hide(_findbar, false);
        _set_focus(Focus::FIND);
        if (*lv_textarea_get_text(_find_field))
            _post_text(UiEvent::Type::Find, lv_textarea_get_text(_find_field));
    }

    void _close_find()
    {
        _hide(_findbar, true);
        _post_text(UiEvent::Type::Find, "");
        if (_focus == Focus::FIND)
            _set_focus(Focus::PAGE);
    }

    /*
     * Menus and dialogs
     */

    lv_obj_t* _open_popup(Popup kind, bool dim)
    {
        if (_popup != Popup::NONE)
            _close_popup(false);
        _popup = kind;
        _popup_field = nullptr;
        lv_group_remove_all_objs(_popup_group);
        lv_indev_set_group(_keypad, _popup_group);

        _backdrop = _plain(lv_display_get_layer_top(_display));
        lv_obj_set_size(_backdrop, int32_t(_size.w), int32_t(_size.h));
        lv_obj_set_style_bg_color(_backdrop, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(_backdrop, dim ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        lv_obj_add_flag(_backdrop, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(_backdrop, _on_backdrop, LV_EVENT_CLICKED, this);

        // the pointer is LVGL's now
        _set_shape(Cursor::Arrow);
        _hide(_tooltip, true);
        return _backdrop;
    }

    // the answer of the popup, for the tab that asked
    void _answer(bool accepted)
    {
        UiEvent event {};
        event.accepted = accepted;
        char const* text = _popup_field ? lv_textarea_get_text(_popup_field) : "";
        copy_cstring(event.text, sizeof(event.text), text);
        switch (_popup) {
        case Popup::DIALOG:
            event.type = UiEvent::Type::DialogClosed;
            break;
        case Popup::SELECT:
            event.type = UiEvent::Type::SelectClosed;
            break;
        case Popup::COLOR: {
            event.type = UiEvent::Type::ColorClosed;
            char const* hex = text[0] == '#' ? text + 1 : text;
            char* end = nullptr;
            event.color = uint32_t(::strtoul(hex, &end, 16));
            if (!*hex || (end && *end))
                event.accepted = false;
            break;
        }
        case Popup::DATE:
            event.type = UiEvent::Type::DateClosed;
            break;
        case Popup::FILES:
            event.type = UiEvent::Type::FilesClosed;
            // the paths, separated by ';', one per line for the tab
            for (char* c = event.text; *c; c++)
                if (*c == ';')
                    *c = '\n';
            break;
        default:
            return;
        }
        _post(event);
    }

    void _close_popup(bool accepted)
    {
        if (_popup == Popup::NONE)
            return;
        _answer(accepted);
        _close_popup_silently();
    }

    void _close_popup_silently()
    {
        if (_popup == Popup::NONE)
            return;
        _popup = Popup::NONE;
        _popup_field = nullptr;
        lv_group_remove_all_objs(_popup_group);
        lv_indev_set_group(_keypad, _group);
        lv_obj_delete_async(_backdrop);
        _backdrop = nullptr;
        free(_select_items);
        _select_items = nullptr;
        _select_count = 0;
        if (_focus == Focus::LOCATION)
            lv_group_focus_obj(_location);
        else if (_focus == Focus::FIND)
            lv_group_focus_obj(_find_field);
    }

    // places a box at the point, inside the window
    void _place(lv_obj_t* box, int x, int y)
    {
        lv_obj_update_layout(box);
        int const w = lv_obj_get_width(box), h = lv_obj_get_height(box);
        if (x + w > int(_size.w) - 4)
            x = int(_size.w) - 4 - w;
        if (y + h > int(_size.h) - 4)
            y = int(_size.h) - 4 - h;
        lv_obj_set_pos(box, x < 4 ? 4 : x, y < 4 ? 4 : y);
    }

    lv_obj_t* _menu_box(int width)
    {
        lv_obj_t* box = _box(_backdrop);
        lv_obj_set_width(box, width);
        lv_obj_set_height(box, LV_SIZE_CONTENT);
        lv_obj_set_style_max_height(box, int32_t(_size.h) - 8, 0);
        lv_obj_add_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        return box;
    }

    void _open_app_menu()
    {
        Tab const* tab = _active();
        _open_popup(Popup::MENU, false);
        lv_obj_t* box = _menu_box(int(_font_size) * 16);
        if (_navigation_in_menu) {
            _item(box, "Back", CMD_BACK, tab && tab->can_go_back);
            _item(box, "Forward", CMD_FORWARD, tab && tab->can_go_forward);
            _item(box, "Reload", CMD_RELOAD);
            _item(box, "Home", CMD_HOME);
            _separator(box);
        }
        _item(box, "New Tab                  Ctrl+T", CMD_NEW_TAB);
        _item(box, "Close Tab                Ctrl+W", CMD_CLOSE_TAB);
        _separator(box);
        _item(box, "Find in Page...          Ctrl+F", CMD_FIND);
        char zoom[64];
        snprintf(zoom, sizeof(zoom), "Reset Zoom (%d%%)       Ctrl+0", tab ? tab->zoom : 100);
        _item(box, "Zoom In                  Ctrl++", CMD_ZOOM_IN);
        _item(box, "Zoom Out                 Ctrl+-", CMD_ZOOM_OUT);
        _item(box, zoom, CMD_ZOOM_RESET);
        _separator(box);
        _item(box, "View Page Source         Ctrl+U", CMD_VIEW_SOURCE);
        _item(box, "Settings", CMD_SETTINGS);
        _item(box, "About Ladybird", CMD_ABOUT);
        lv_area_t area;
        lv_obj_get_coords(_menu, &area);
        _place(box, area.x2 - int(_font_size) * 16, area.y2 + 2);
    }

    void _open_context_menu(ContextMenu const& menu)
    {
        _menu_request = menu;
        _open_popup(Popup::MENU, false);
        lv_obj_t* box = _menu_box(int(_font_size) * 14);
        bool const about_page = !menu.editable && !menu.has_selection;
        if (menu.link) {
            _item(box, "Open Link in New Tab", CMD_OPEN_LINK);
            _item(box, "Copy Link Address", CMD_COPY_LINK);
            _separator(box);
        }
        if (menu.image) {
            _item(box, "Open Image in New Tab", CMD_OPEN_IMAGE);
            _item(box, "Copy Image Address", CMD_COPY_IMAGE);
            _separator(box);
        }
        if (about_page && !menu.link && !menu.image) {
            _item(box, "Back", CMD_BACK, menu.can_go_back);
            _item(box, "Forward", CMD_FORWARD, menu.can_go_forward);
            _item(box, "Reload", CMD_RELOAD);
            _separator(box);
        }
        if (menu.editable)
            _item(box, "Cut", CMD_CUT);
        if (menu.editable || menu.has_selection)
            _item(box, "Copy", CMD_COPY);
        if (menu.editable)
            _item(box, "Paste", CMD_PASTE);
        _item(box, "Select All", CMD_SELECT_ALL);
        if (about_page) {
            _separator(box);
            _item(box, "View Page Source", CMD_VIEW_SOURCE);
        }
        _place(box, menu.x, menu.y + int(_top()));
    }

    lv_obj_t* _dialog_box(char const* message)
    {
        lv_obj_t* box = _box(_backdrop);
        int const width = min(int(_font_size) * 30, int(_size.w) - 32);
        lv_obj_set_width(box, width);
        lv_obj_set_height(box, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(box, 14, 0);
        lv_obj_set_style_pad_row(box, 10, 0);
        if (message && *message) {
            lv_obj_t* label = _label(box, message);
            lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
            lv_obj_set_width(label, LV_PCT(100));
        }
        return box;
    }

    void _dialog_field(lv_obj_t* box, char const* text, char const* placeholder)
    {
        _popup_field = _field(box, text, placeholder);
        lv_obj_set_width(_popup_field, LV_PCT(100));
        lv_obj_add_event_cb(_popup_field, _on_popup_field, LV_EVENT_READY, this);
        lv_group_add_obj(_popup_group, _popup_field);
        lv_group_focus_obj(_popup_field);
        lv_obj_add_state(_popup_field, LV_STATE_FOCUSED);
    }

    void _dialog_buttons(lv_obj_t* box, char const* ok, char const* cancel)
    {
        lv_obj_t* row = _plain(box);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 8, 0);
        if (cancel)
            _text_button(row, cancel, CMD_CANCEL);
        _text_button(row, ok, CMD_OK);
    }

    void _center_dialog(lv_obj_t* box)
    {
        lv_obj_update_layout(box);
        _place(box, (int(_size.w) - lv_obj_get_width(box)) / 2, int(_top()) + 24);
    }

    void _open_dialog(DialogKind kind, char const* message, char const* default_text)
    {
        _dialog_kind = kind;
        _open_popup(Popup::DIALOG, true);
        lv_obj_t* box = _dialog_box(message);
        switch (kind) {
        case DialogKind::Alert:
            _dialog_buttons(box, "OK", nullptr);
            break;
        case DialogKind::Confirm:
            _dialog_buttons(box, "OK", "Cancel");
            break;
        case DialogKind::Prompt:
            _dialog_field(box, default_text, "");
            _dialog_buttons(box, "OK", "Cancel");
            break;
        case DialogKind::BeforeUnload:
            _dialog_buttons(box, "Leave", "Stay");
            break;
        }
        _center_dialog(box);
    }

    // what the browser tells, which no tab waits for
    void _open_notice(char const* text)
    {
        _open_popup(Popup::NOTICE, true);
        lv_obj_t* box = _dialog_box(text);
        _dialog_buttons(box, "OK", nullptr);
        _center_dialog(box);
    }

    void _open_select(SelectItem* items, unsigned count, int x, int y, int min_width)
    {
        _open_popup(Popup::SELECT, false);
        _select_items = items;
        _select_count = count;
        lv_obj_t* box = _menu_box(max(min_width, int(_font_size) * 10));
        lv_obj_t* chosen = nullptr;
        for (unsigned i = 0; i < _select_count; i++) {
            SelectItem const& entry = _select_items[i];
            switch (entry.kind) {
            case SelectItem::Kind::Separator:
                _separator(box);
                break;
            case SelectItem::Kind::Group: {
                lv_obj_t* label = _label(box, entry.label);
                lv_obj_set_style_pad_hor(label, 6, 0);
                lv_obj_set_style_text_color(label, lv_color_hex(0x606068), 0);
                break;
            }
            case SelectItem::Kind::Option: {
                lv_obj_t* item = _item(box, entry.label, CMD_SELECT + i, !entry.disabled, entry.selected);
                if (entry.selected)
                    chosen = item;
                break;
            }
            }
        }
        _place(box, x, y + int(_top()));
        if (chosen) {
            lv_group_focus_obj(chosen);
            lv_obj_scroll_to_view(chosen, LV_ANIM_OFF);
        }
    }

    void _open_color(uint32_t color)
    {
        static uint32_t const palette[] = {
            0x000000, 0x404040, 0x808080, 0xc0c0c0, 0xffffff, 0x800000, 0xff0000, 0xff8000,
            0xffff00, 0x008000, 0x00ff00, 0x008080, 0x00ffff, 0x000080, 0x0000ff, 0x800080,
        };
        _open_popup(Popup::COLOR, true);
        lv_obj_t* box = _dialog_box("Choose a color");
        lv_obj_t* grid = _plain(box);
        lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_column(grid, 6, 0);
        lv_obj_set_style_pad_row(grid, 6, 0);
        for (uint32_t c : palette) {
            lv_obj_t* swatch = _plain(grid);
            int const size = int(_font_size) * 3 / 2;
            lv_obj_set_size(swatch, size, size);
            lv_obj_set_style_bg_color(swatch, lv_color_hex(c), 0);
            lv_obj_set_style_bg_opa(swatch, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(swatch, lv_color_hex(0x808088), 0);
            lv_obj_set_style_border_width(swatch, 1, 0);
            lv_obj_set_style_radius(swatch, 4, 0);
            lv_obj_add_flag(swatch, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_user_data(swatch, reinterpret_cast<void*>(uintptr_t(CMD_COLOR + c)));
            lv_obj_add_event_cb(swatch, _on_command, LV_EVENT_CLICKED, this);
        }
        char hex[16];
        snprintf(hex, sizeof(hex), "#%06x", color & 0xffffff);
        _dialog_field(box, hex, "#rrggbb");
        _dialog_buttons(box, "OK", "Cancel");
        _center_dialog(box);
    }

    void _open_date(char const* type, char const* value)
    {
        char const* format = !::strcmp(type, "time") ? "HH:MM"
            : !::strcmp(type, "datetime-local")      ? "YYYY-MM-DDTHH:MM"
            : !::strcmp(type, "month")               ? "YYYY-MM"
            : !::strcmp(type, "week")                ? "YYYY-Www"
                                                     : "YYYY-MM-DD";
        char message[96];
        snprintf(message, sizeof(message), "Enter a %s (%s)", type, format);
        _open_popup(Popup::DATE, true);
        lv_obj_t* box = _dialog_box(message);
        _dialog_field(box, value, format);
        _dialog_buttons(box, "OK", "Cancel");
        _center_dialog(box);
    }

    void _open_files(bool multiple)
    {
        _open_popup(Popup::FILES, true);
        lv_obj_t* box = _dialog_box(multiple ? "The paths of the files to upload, separated by ';'" : "The path of the file to upload");
        _dialog_field(box, "", "/path/to/file");
        _dialog_buttons(box, "Open", "Cancel");
        _center_dialog(box);
    }

    // the keys while a menu or dialog is open
    void _popup_key(Input::Keycode key, Codepoint c)
    {
        if (key == Input::KEY_ESC) {
            _close_popup(false);
            return;
        }
        bool const field = _popup_field != nullptr;
        if (!field && (key == Input::KEY_ENTER || key == Input::KEY_KPENTER) && (_popup == Popup::DIALOG || _popup == Popup::NOTICE)) {
            _close_popup(true);
            return;
        }
        if (!field && key == Input::KEY_UP) {
            _press_lvgl_key(LV_KEY_PREV, key);
            return;
        }
        if (!field && key == Input::KEY_DOWN) {
            _press_lvgl_key(LV_KEY_NEXT, key);
            return;
        }
        if (uint32_t const lv_key = lvgl_key(key, c))
            _press_lvgl_key(lv_key, key);
    }

    /*
     * The window's parts
     */

    void _create_widgets()
    {
        lv_obj_t* screen = lv_display_get_screen_active(_display);
        lv_obj_set_style_bg_color(screen, lv_color_hex(0xffffff), 0);
        lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

        _page = lv_image_create(screen);
        lv_obj_remove_flag(_page, LV_OBJ_FLAG_CLICKABLE);

        _tabbar = _plain(screen);
        lv_obj_set_style_bg_color(_tabbar, lv_color_hex(0xcfcfd6), 0);
        lv_obj_set_style_bg_opa(_tabbar, LV_OPA_COVER, 0);
        lv_obj_set_flex_flow(_tabbar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(_tabbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_pad_left(_tabbar, 4, 0);
        lv_obj_set_style_pad_column(_tabbar, 2, 0);

        _toolbar = _plain(screen);
        lv_obj_set_style_bg_color(_toolbar, lv_color_hex(0xf2f2f5), 0);
        lv_obj_set_style_bg_opa(_toolbar, LV_OPA_COVER, 0);
        lv_obj_set_flex_flow(_toolbar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(_toolbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_all(_toolbar, 4, 0);
        lv_obj_set_style_pad_column(_toolbar, 4, 0);

        int const button = int(_toolbar_height) - 8;
        if (!_navigation_in_menu) {
            _back = _symbol_button(_toolbar, LV_SYMBOL_LEFT, button);
            _forward = _symbol_button(_toolbar, LV_SYMBOL_RIGHT, button);
            _reload = _symbol_button(_toolbar, LV_SYMBOL_REFRESH, button);
            _home = _symbol_button(_toolbar, LV_SYMBOL_HOME, button);
        }

        _location = _field(_toolbar, "", "Search or enter address");
        lv_obj_set_flex_grow(_location, 1);
        lv_obj_set_height(_location, button);
        lv_obj_set_style_pad_ver(_location, 2, 0);
        lv_obj_add_event_cb(_location, _on_location, LV_EVENT_ALL, this);
        lv_group_add_obj(_group, _location);
        lv_obj_remove_state(_location, LV_STATE_FOCUSED);

        _zoom = lv_button_create(_toolbar);
        lv_obj_set_height(_zoom, button);
        lv_obj_set_style_shadow_width(_zoom, 0, 0);
        lv_obj_set_style_pad_hor(_zoom, 8, 0);
        lv_obj_set_style_pad_ver(_zoom, 0, 0);
        lv_obj_t* zoom_label = _label(_zoom, "100%");
        lv_obj_center(zoom_label);
        lv_obj_add_event_cb(_zoom, _on_button, LV_EVENT_CLICKED, this);
        lv_group_remove_obj(_zoom);
        _hide(_zoom, true);

        _menu = _symbol_button(_toolbar, LV_SYMBOL_BARS, button);

        // over the page
        _findbar = _box(screen);
        lv_obj_set_flex_flow(_findbar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(_findbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_size(_findbar, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        _find_field = _field(_findbar, "", "Find in page");
        lv_obj_set_width(_find_field, int32_t(_font_size) * 12);
        lv_obj_add_event_cb(_find_field, _on_find, LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(_find_field, _on_find, LV_EVENT_READY, this);
        lv_group_add_obj(_group, _find_field);
        _find_result = _label(_findbar, "");
        lv_obj_set_width(_find_result, int32_t(_font_size) * 5);
        char const* const symbols[] = { LV_SYMBOL_UP, LV_SYMBOL_DOWN, LV_SYMBOL_CLOSE };
        for (unsigned i = 0; i < 3; i++) {
            lv_obj_t* find_button = _symbol_button(_findbar, symbols[i], button - 4);
            lv_obj_remove_event_cb(find_button, _on_button);
            lv_obj_set_user_data(find_button, reinterpret_cast<void*>(uintptr_t(i + 1)));
            lv_obj_add_event_cb(find_button, _on_find, LV_EVENT_CLICKED, this);
        }
        _hide(_findbar, true);

        _suggest = _box(screen);
        lv_obj_set_height(_suggest, LV_SIZE_CONTENT);
        _hide(_suggest, true);

        _status = _label(screen, "");
        lv_obj_set_style_bg_color(_status, lv_color_hex(0xf2f2f5), 0);
        lv_obj_set_style_bg_opa(_status, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(_status, lv_color_hex(0xa0a0a8), 0);
        lv_obj_set_style_border_width(_status, 1, 0);
        lv_obj_set_style_pad_hor(_status, 6, 0);
        lv_obj_set_style_pad_ver(_status, 2, 0);
        lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS);
        _hide(_status, true);

        _tooltip = _label(screen, "");
        lv_obj_set_style_bg_color(_tooltip, lv_color_hex(0xffffe0), 0);
        lv_obj_set_style_bg_opa(_tooltip, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(_tooltip, lv_color_hex(0x808080), 0);
        lv_obj_set_style_border_width(_tooltip, 1, 0);
        lv_obj_set_style_pad_all(_tooltip, 4, 0);
        _hide(_tooltip, true);

        _layout();
        _update_toolbar();
    }

    // the parts for the window's size
    void _layout()
    {
        int32_t const w = int32_t(_size.w);
        lv_obj_set_pos(_tabbar, 0, 0);
        lv_obj_set_size(_tabbar, w, int32_t(_tab_height));
        lv_obj_set_pos(_toolbar, 0, int32_t(_tab_height));
        lv_obj_set_size(_toolbar, w, int32_t(_toolbar_height));
        lv_obj_set_pos(_page, 0, int32_t(_top()));
        lv_image_set_src(_page, &_page_dsc);
        lv_obj_set_size(_page, int32_t(_page_w), int32_t(_page_h));
        lv_obj_update_layout(_findbar);
        lv_obj_set_pos(_findbar, w - lv_obj_get_width(_findbar) - 8, int32_t(_top()) + 6);
        lv_obj_set_style_max_width(_status, w / 2, 0);
        lv_obj_set_style_max_width(_tooltip, min(w - 16, int32_t(_font_size) * 24), 0);
        _rebuild_tabs();
    }

    void _rebuild_tabs()
    {
        lv_obj_clean(_tabbar);
        int const plus = int(_tab_height) - 6;
        int const available = int(_size.w) - 8 - plus - 2 * int(_num_shown);
        int const width = _num_shown ? max(min(available / int(_num_shown), int(_font_size) * 13), int(_font_size) * 3) : 0;

        for (unsigned i = 0; i < _num_shown; i++) {
            Tab const& tab = _shown[i];
            bool const active = tab.id == _shown_active;
            lv_obj_t* button = _plain(_tabbar);
            lv_obj_set_size(button, width, int32_t(_tab_height) - 4);
            lv_obj_set_style_bg_color(button, lv_color_hex(active ? 0xf2f2f5 : 0xe0e0e6), 0);
            lv_obj_set_style_bg_color(button, lv_color_hex(0xeaeaf0), LV_STATE_HOVERED);
            lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(button, 6, 0);
            lv_obj_set_style_pad_hor(button, 6, 0);
            lv_obj_set_style_pad_column(button, 4, 0);
            lv_obj_set_flex_flow(button, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(button, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_user_data(button, reinterpret_cast<void*>(uintptr_t(tab.id)));
            lv_obj_add_event_cb(button, _on_tab, LV_EVENT_CLICKED, this);

            if (tab.has_icon) {
                lv_image_dsc_t& icon = _icons[i];
                icon = {};
                icon.header.magic = LV_IMAGE_HEADER_MAGIC;
                icon.header.cf = LV_COLOR_FORMAT_ARGB8888;
                icon.header.w = FAVICON_SIZE;
                icon.header.h = FAVICON_SIZE;
                icon.header.stride = FAVICON_SIZE * 4;
                icon.data_size = FAVICON_SIZE * FAVICON_SIZE * 4;
                icon.data = reinterpret_cast<uint8_t const*>(tab.icon);
                lv_obj_t* image = lv_image_create(button);
                lv_image_set_src(image, &icon);
            }
            lv_obj_t* title = _label(button, tab.title.length() > 1 ? tab.title.string()
                                           : tab.url.length() > 1  ? tab.url.string()
                                                                   : "New Tab");
            lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_flex_grow(title, 1);
            if (_font)
                lv_obj_set_height(title, lv_font_get_line_height(_font)); // one line, cut with dots

            lv_obj_t* close = _plain(button);
            lv_obj_set_size(close, int32_t(_font_size) + 4, int32_t(_font_size) + 4);
            lv_obj_set_style_radius(close, 4, 0);
            lv_obj_set_style_bg_color(close, lv_color_hex(0xc8c8d0), LV_STATE_HOVERED);
            lv_obj_set_style_bg_opa(close, LV_OPA_COVER, LV_STATE_HOVERED);
            lv_obj_add_flag(close, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t* cross = _label(close, "\xc3\x97"); // ×
            lv_obj_center(cross);
            lv_obj_set_user_data(close, reinterpret_cast<void*>(uintptr_t(tab.id)));
            lv_obj_add_event_cb(close, _on_close_tab, LV_EVENT_CLICKED, this);
        }

        lv_obj_t* add = _plain(_tabbar);
        lv_obj_set_size(add, plus, plus);
        lv_obj_set_style_radius(add, 6, 0);
        lv_obj_set_style_bg_color(add, lv_color_hex(0xe0e0e6), LV_STATE_HOVERED);
        lv_obj_set_style_bg_opa(add, LV_OPA_COVER, LV_STATE_HOVERED);
        lv_obj_set_style_margin_bottom(add, 2, 0);
        lv_obj_add_flag(add, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(add, nullptr);
        lv_obj_add_event_cb(add, _on_tab, LV_EVENT_CLICKED, this);
        lv_obj_center(_label(add, "+"));
    }

    void _update_toolbar()
    {
        Tab const* tab = _active();
        auto set_enabled = [](lv_obj_t* obj, bool enabled) {
            if (!obj)
                return;
            if (enabled)
                lv_obj_remove_state(obj, LV_STATE_DISABLED);
            else
                lv_obj_add_state(obj, LV_STATE_DISABLED);
        };
        set_enabled(_back, tab && tab->can_go_back);
        set_enabled(_forward, tab && tab->can_go_forward);
        lv_obj_set_style_border_color(_location, tab && tab->loading ? lv_palette_main(LV_PALETTE_BLUE) : lv_color_hex(0xb0b0b8), 0);
        if (_focus != Focus::LOCATION)
            lv_textarea_set_text(_location, tab ? tab->url.string() : "");
        int const zoom = tab ? tab->zoom : 100;
        _hide(_zoom, zoom == 100);
        lv_label_set_text_fmt(lv_obj_get_child(_zoom, 0), "%d%%", zoom);
    }

    void _load_font()
    {
        char const* path = "/usr/share/fonts/liberation-fonts/LiberationSans-Regular.ttf";
        FILE* file = fopen(path, "rb");
        if (!file) {
            warning("ladybird: no font for the window at ", path);
            return;
        }
        fseek(file, 0, SEEK_END);
        long size = ftell(file);
        fseek(file, 0, SEEK_SET);
        void* data = malloc(size_t(size));
        if (data && fread(data, 1, size_t(size), file) == size_t(size))
            _font = lv_tiny_ttf_create_data(data, size_t(size), int32_t(_font_size));
        fclose(file);
    }

    void _apply_size(Area size)
    {
        if (size == _size || !size.count() || size.h <= _top())
            return;

        _size = size;
        _gui.buffer({ .area = size, .alpha = false });
        _fb.construct(_env.rm(), _gui.framebuffer.dataspace());
        if (_view.constructed())
            _view->area(size);
        else
            _view.construct(_gui, Gui::Rect { Gui::Point { 0, 0 }, size });

        {
            Locker locker(_page_mutex);
            _page_w = size.w;
            _page_h = size.h - _top();
            free(_page_buf);
            _page_buf = static_cast<uint32_t*>(calloc(size_t(_page_w) * _page_h, 4));
            for (size_t i = 0; i < size_t(_page_w) * _page_h; i++)
                _page_buf[i] = 0xffffffff;
            _page_dsc = {};
            _page_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            _page_dsc.header.cf = LV_COLOR_FORMAT_XRGB8888;
            _page_dsc.header.w = _page_w;
            _page_dsc.header.h = _page_h;
            _page_dsc.header.stride = _page_w * 4;
            _page_dsc.data_size = _page_w * _page_h * 4;
            _page_dsc.data = reinterpret_cast<uint8_t const*>(_page_buf);
        }

        uint32_t const buf_size = uint32_t(size.count() * 4);
        if (!_display) {
            _load_font();
            _display = lv_display_create(int32_t(size.w), int32_t(size.h));
            lv_display_set_user_data(_display, this);
            lv_sysmon_performance_pause(_display);
            lv_display_set_color_format(_display, LV_COLOR_FORMAT_XRGB8888);
            lv_display_set_buffers(_display, _fb->local_addr<uint8_t>(), nullptr, buf_size, LV_DISPLAY_RENDER_MODE_DIRECT);
            lv_display_set_flush_cb(_display, _flush);

            _pointer = lv_indev_create();
            lv_indev_set_user_data(_pointer, this);
            lv_indev_set_type(_pointer, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(_pointer, _read_pointer);
            lv_indev_set_display(_pointer, _display);

            _group = lv_group_create();
            _popup_group = lv_group_create();
            _keypad = lv_indev_create();
            lv_indev_set_user_data(_keypad, this);
            lv_indev_set_type(_keypad, LV_INDEV_TYPE_KEYPAD);
            lv_indev_set_read_cb(_keypad, _read_keypad);
            lv_indev_set_display(_keypad, _display);
            lv_indev_set_group(_keypad, _group);

            _create_widgets();
        } else {
            if (_popup != Popup::NONE)
                _close_popup(false);
            lv_display_set_resolution(_display, int32_t(size.w), int32_t(size.h));
            lv_display_set_buffers(_display, _fb->local_addr<uint8_t>(), nullptr, buf_size, LV_DISPLAY_RENDER_MODE_DIRECT);
            _layout();
            lv_obj_invalidate(lv_display_get_screen_active(_display));
        }

        UiEvent event {};
        event.type = UiEvent::Type::Resize;
        event.x = int(_page_w);
        event.y = int(_page_h);
        _post(event);
        log("ladybird: window ", size.w, "x", size.h);
    }

    void _handle_mode()
    {
        Area size {};
        _gui.window().with_result(
            [&](Gui::Rect rect) { size = rect.area; },
            [&](Gui::Undefined) {
                _gui.panorama().with_result(
                    [&](Gui::Rect rect) { if (!_display) size = rect.area; },
                    [&](Gui::Undefined) {});
            });
        _apply_size(size);

        // the browser starts with the size of the page known
        if (!_browser_started && _display) {
            _browser_started = true;
            LadybirdGenode::set_ui(*this, int(_page_w), int(_page_h));
            LadybirdGenode::start_browser(_argc, _argv);
        }
    }

    /*
     * Genode's clipboard and pointer shapes
     */

    void _report_clipboard(char const* text)
    {
        _clipboard = text;
        if (_clipboard_reporter.constructed())
            _clipboard_reporter->generate([&](Generator& g) { g.append_quoted(text, ::strlen(text)); });
    }

    // The ROM is empty before anything is copied. Its dataspace is attached only if it has content, as the exception of
    // an invalid dataspace is not caught in code built with Ladybird's compiler.
    void _attach_clipboard()
    {
        _clipboard_ds.destruct();
        Rom_dataspace_capability const ds = _clipboard_rom->dataspace();
        if (ds.valid() && Dataspace_client(ds).size())
            _clipboard_ds.construct(_env.rm(), ds);
    }

    void _handle_clipboard()
    {
        if (!_clipboard_rom->update())
            _attach_clipboard();
        if (!_clipboard_ds.constructed())
            return;
        char text[2048];
        size_t length = 0;
        Node const node { Const_byte_range_ptr(_clipboard_ds->local_addr<char>(), _clipboard_ds->size()) };
        node.for_each_quoted_line([&](auto const& line) {
            String<1024> const unquoted { line };
            size_t const n = min(unquoted.length() - 1, sizeof(text) - 2 - length);
            ::memcpy(text + length, unquoted.string(), n);
            length += n;
            if (!line.last && length < sizeof(text) - 2)
                text[length++] = '\n';
        });
        text[length] = 0;
        if (_clipboard == text)
            return;
        _clipboard = text;
        _post_text(UiEvent::Type::Clipboard, text);
    }

    void _set_shape(Cursor shape)
    {
        if (!_shape_report.constructed() || shape == _reported_shape)
            return;
        _reported_shape = shape;

        Shape_report& report = *_shape_ds->local_addr<Shape_report>();
        ::memset(&report, 0, sizeof(report));
        auto draw = [&](char const* const* rows, unsigned height, unsigned x_hot, unsigned y_hot) {
            report.visible = true;
            report.width = unsigned(::strlen(rows[0]));
            report.height = height;
            report.x_hot = x_hot;
            report.y_hot = y_hot;
            for (unsigned y = 0; y < height; y++) {
                for (unsigned x = 0; x < report.width && rows[y][x]; x++) {
                    unsigned char* pixel = &report.shape[(y * report.width + x) * 4];
                    char const c = rows[y][x];
                    unsigned char const value = c == '#' ? 0 : 255;
                    pixel[0] = pixel[1] = pixel[2] = value;
                    pixel[3] = (c == '#' || c == 'o') ? 255 : 0;
                }
            }
        };
        switch (shape) {
        case Cursor::Arrow:
            break; // invisible: the pointer's own
        case Cursor::Hand:
            draw(HAND_SHAPE, sizeof(HAND_SHAPE) / sizeof(HAND_SHAPE[0]), 5, 0);
            break;
        case Cursor::IBeam:
            draw(IBEAM_SHAPE, sizeof(IBEAM_SHAPE) / sizeof(IBEAM_SHAPE[0]), 3, 8);
            break;
        case Cursor::Hidden:
            report.visible = true;
            report.width = report.height = 1;
            break;
        }
        _shape_report->submit(sizeof(Shape_report));
    }

    /*
     * Input
     */

    unsigned _modifier_of(Input::Keycode key)
    {
        switch (key) {
        case Input::KEY_LEFTSHIFT:
        case Input::KEY_RIGHTSHIFT: return MOD_SHIFT;
        case Input::KEY_LEFTCTRL:
        case Input::KEY_RIGHTCTRL: return MOD_CTRL;
        case Input::KEY_LEFTALT:
        case Input::KEY_RIGHTALT: return MOD_ALT;
        case Input::KEY_LEFTMETA:
        case Input::KEY_RIGHTMETA: return MOD_SUPER;
        default: return 0;
        }
    }

    static unsigned _button_of(Input::Keycode key)
    {
        switch (key) {
        case Input::BTN_LEFT:
        case Input::BTN_TOUCH: return BUTTON_PRIMARY;
        case Input::BTN_RIGHT: return BUTTON_SECONDARY;
        case Input::BTN_MIDDLE: return BUTTON_MIDDLE;
        default: return 0;
        }
    }

    void _switch_tab(int index)
    {
        if (_num_shown && index >= 0)
            _post_simple(UiEvent::Type::ActivateTab, _shown[unsigned(index) % _num_shown].id);
    }

    // the browser's own keys, true if taken
    bool _handle_shortcut(Input::Keycode key)
    {
        bool const ctrl = _modifiers & MOD_CTRL, shift = _modifiers & MOD_SHIFT, alt = _modifiers & MOD_ALT;
        Tab const* tab = _active();

        if ((ctrl && key == Input::KEY_L) || key == Input::KEY_F6) {
            _set_focus(Focus::LOCATION);
            return true;
        }
        if (ctrl && key == Input::KEY_T) {
            _new_tab();
            return true;
        }
        if (ctrl && (key == Input::KEY_W || key == Input::KEY_F4)) {
            if (tab)
                _post_simple(UiEvent::Type::CloseTab, tab->id);
            return true;
        }
        if (ctrl && key == Input::KEY_TAB) {
            _switch_tab(_active_index() + (shift ? int(_num_shown) - 1 : 1));
            return true;
        }
        if (ctrl && key >= Input::KEY_1 && key <= Input::KEY_9) {
            _switch_tab(key == Input::KEY_9 ? int(_num_shown) - 1 : int(key - Input::KEY_1));
            return true;
        }
        if ((ctrl && key == Input::KEY_F) || (key == Input::KEY_F3 && !_visible(_findbar))) {
            _open_find();
            return true;
        }
        if (key == Input::KEY_F3) {
            _post_simple(shift ? UiEvent::Type::FindPrevious : UiEvent::Type::FindNext);
            return true;
        }
        if (ctrl && (key == Input::KEY_EQUAL || key == Input::KEY_KPPLUS)) {
            _post_action(Action::ZoomIn);
            return true;
        }
        if (ctrl && (key == Input::KEY_MINUS || key == Input::KEY_KPMINUS)) {
            _post_action(Action::ZoomOut);
            return true;
        }
        if (ctrl && (key == Input::KEY_0 || key == Input::KEY_KP0)) {
            _post_action(Action::ZoomReset);
            return true;
        }
        if (ctrl && key == Input::KEY_U) {
            _post_action(Action::ViewSource);
            return true;
        }
        if (alt && key == Input::KEY_LEFT) {
            _post_simple(UiEvent::Type::Back);
            return true;
        }
        if (alt && key == Input::KEY_HOME) {
            _go_home();
            return true;
        }
        if (alt && key == Input::KEY_RIGHT) {
            _post_simple(UiEvent::Type::Forward);
            return true;
        }
        if (key == Input::KEY_F5 || (ctrl && key == Input::KEY_R)) {
            _post_simple(UiEvent::Type::Reload);
            return true;
        }
        if (ctrl && _focus == Focus::PAGE) {
            switch (key) {
            case Input::KEY_C: _post_action(Action::Copy); return true;
            case Input::KEY_X: _post_action(Action::Cut); return true;
            case Input::KEY_V: _post_action(Action::Paste); return true;
            case Input::KEY_A: _post_action(Action::SelectAll); return true;
            default: break;
            }
        }
        return false;
    }

    // a key for a field of the window, true if taken
    bool _handle_field_key(Input::Keycode key, Codepoint c)
    {
        lv_obj_t* field = _focus == Focus::LOCATION ? _location : _find_field;
        bool const ctrl = _modifiers & MOD_CTRL;

        if (ctrl && key == Input::KEY_V) {
            lv_textarea_add_text(field, _clipboard.string());
            return true;
        }
        if (ctrl && (key == Input::KEY_C || key == Input::KEY_X)) {
            _report_clipboard(lv_textarea_get_text(field));
            _post_text(UiEvent::Type::Clipboard, _clipboard.string());
            if (key == Input::KEY_X)
                lv_textarea_set_text(field, "");
            return true;
        }
        if (ctrl && key == Input::KEY_A) {
            lv_textarea_set_cursor_pos(field, LV_TEXTAREA_CURSOR_LAST);
            return true;
        }
        if (ctrl || (_modifiers & MOD_ALT))
            return true;

        if (_focus == Focus::FIND) {
            if (key == Input::KEY_ESC) {
                _close_find();
                return true;
            }
            if ((key == Input::KEY_ENTER || key == Input::KEY_KPENTER) && (_modifiers & MOD_SHIFT)) {
                _post_simple(UiEvent::Type::FindPrevious);
                return true;
            }
        }
        if (_focus == Focus::LOCATION && _num_suggestions && (key == Input::KEY_UP || key == Input::KEY_DOWN)) {
            int const n = int(_num_suggestions);
            _suggestion = key == Input::KEY_DOWN ? (_suggestion + 1 < n ? _suggestion + 1 : -1)
                                                 : (_suggestion < 0 ? n - 1 : _suggestion - 1);
            _show_suggestions();
            return true;
        }

        if (uint32_t const lv_key = lvgl_key(key, c))
            _press_lvgl_key(lv_key, key);
        return true;
    }

    void _post_key(UiEvent::Type type, Input::Keycode key, uint32_t code_point)
    {
        UiEvent event {};
        event.type = type;
        event.keycode = unsigned(key);
        event.code_point = code_point;
        event.modifiers = _modifiers;
        _post(event);
    }

    void _update_pointer_hints()
    {
        bool const over_page = !_over_lvgl();
        _set_shape(over_page ? _page_cursor : Cursor::Arrow);
        if (_visible(_tooltip)) {
            lv_obj_update_layout(_tooltip);
            int x = _x + 12, y = _y + 20;
            if (x + lv_obj_get_width(_tooltip) > int(_size.w))
                x = int(_size.w) - lv_obj_get_width(_tooltip);
            if (y + lv_obj_get_height(_tooltip) > int(_size.h))
                y = _y - lv_obj_get_height(_tooltip) - 4;
            lv_obj_set_pos(_tooltip, x, y);
        }
    }

    void _handle_input()
    {
        _gui.input.for_each_event([&](Input::Event const& ev) {
            if (_verbose)
                log("ladybird: input ", ev);

            auto move_to = [&](int x, int y) {
                if (_gesture != Touch_gesture::NONE) {
                    _touch_move(x, y);
                    return;
                }
                _x = x;
                _y = y;
                if (!_press_in_lvgl && !_over_lvgl())
                    _post_pointer(UiEvent::Type::MouseMove);
                _update_pointer_hints();
            };

            ev.handle_absolute_motion([&](int x, int y) {
                if (!_touch)
                    move_to(x, y);
            });
            ev.handle_touch([&](Input::Touch_id, float x, float y) {
                _touch = true;
                move_to(int(x), int(y));
            });

            ev.handle_wheel([&](int x, int y) {
                if (_over_lvgl())
                    return;
                UiEvent event {};
                event.type = UiEvent::Type::Wheel;
                event.x = _x;
                event.y = _y - int(_top());
                event.buttons = _buttons;
                event.modifiers = _modifiers;
                // a step of a wheel scrolls three lines, down for a negative y
                event.wheel_x = -x * 48;
                event.wheel_y = -y * 48;
                if (_modifiers & MOD_CTRL)
                    _post_action(y > 0 ? Action::ZoomIn : Action::ZoomOut);
                else
                    _post(event);
            });

            ev.handle_press([&](Input::Keycode key, Codepoint c) {
                if (unsigned const button = _button_of(key)) {
                    bool const first = !_buttons;
                    _buttons |= button;
                    if (first)
                        _press_in_lvgl = _over_lvgl();
                    if (_press_in_lvgl) {
                        if (button == BUTTON_PRIMARY) {
                            _lvgl_pressed = true;
                            _lvgl_unread = true;
                            if (_popup == Popup::NONE)
                                _focus_by_press();
                        }
                    } else if (_touch && button == BUTTON_PRIMARY) {
                        _set_focus(Focus::PAGE);
                        _gesture = Touch_gesture::PENDING;
                        _touch_x = _x;
                        _touch_y = _y;
                    } else {
                        _set_focus(Focus::PAGE);
                        _post_pointer(UiEvent::Type::MouseDown, button);
                    }
                    return;
                }
                if (unsigned const modifier = _modifier_of(key)) {
                    _modifiers |= modifier;
                    if (_focus == Focus::PAGE && _popup == Popup::NONE)
                        _post_key(UiEvent::Type::KeyDown, key, 0);
                    return;
                }
                // A press of KEY_UNKNOWN with a character is a repetition of the held key (see handle_repeat), or,
                // with no key held, a character without a key, e.g. of an on-screen keyboard.
                if (key == Input::KEY_UNKNOWN && _held_key != Input::KEY_UNKNOWN)
                    return;
                if (key != Input::KEY_UNKNOWN)
                    _held_key = key;
                _last_code = key;
                if (_popup != Popup::NONE) {
                    _popup_key(key, c);
                    return;
                }
                if (_handle_shortcut(key))
                    return;
                if (_focus != Focus::PAGE) {
                    _handle_field_key(key, c);
                    return;
                }
                _post_key(UiEvent::Type::KeyDown, key, c.valid() ? c.value : 0);
            });

            ev.handle_repeat([&](Codepoint c) {
                // only while a key is held: without, the event is a character without a key, which the press took
                if (_held_key == Input::KEY_UNKNOWN)
                    return;
                if (_key_down) {
                    _push_key(_last_key, false);
                    _push_key(_last_key, true);
                    return;
                }
                if (_focus == Focus::PAGE && _popup == Popup::NONE && _last_code != Input::KEY_UNKNOWN)
                    _post_key(UiEvent::Type::KeyDown, _last_code, c.valid() ? c.value : 0);
            });

            ev.handle_release([&](Input::Keycode key) {
                if (unsigned const button = _button_of(key)) {
                    _buttons &= ~button;
                    if (_press_in_lvgl) {
                        if (button == BUTTON_PRIMARY)
                            _lvgl_pressed = false;
                    } else if (_gesture != Touch_gesture::NONE) {
                        if (_gesture == Touch_gesture::PENDING)
                            _tap();
                        _gesture = Touch_gesture::NONE;
                    } else {
                        _post_pointer(UiEvent::Type::MouseUp, button);
                    }
                    if (!_buttons)
                        _press_in_lvgl = false;
                    return;
                }
                if (unsigned const modifier = _modifier_of(key)) {
                    _modifiers &= ~modifier;
                    if (_focus == Focus::PAGE && _popup == Popup::NONE)
                        _post_key(UiEvent::Type::KeyUp, key, 0);
                    return;
                }
                if (key == _held_key)
                    _held_key = Input::KEY_UNKNOWN;
                if (_key_down && key == _last_code) {
                    _key_down = false;
                    _push_key(_last_key, false);
                    return;
                }
                if (_focus == Focus::PAGE && _popup == Popup::NONE)
                    _post_key(UiEvent::Type::KeyUp, key, 0);
            });
        });
    }

    /*
     * What the tabs told
     */

    void _handle_state()
    {
        if (!_display)
            return;

        bool tabs_changed, hints_changed, find_changed, copied_changed, frame;
        Popup request;
        String<2048> link, copied;
        String<1024> tip;
        String<2048> request_text;
        String<1024> request_default;
        unsigned find_current;
        int find_total;
        SelectItem* select_items = nullptr;
        unsigned select_count = 0;
        int request_x, request_y, request_width;
        uint32_t request_color;
        bool request_multiple;
        DialogKind request_dialog;
        ContextMenu request_menu;
        {
            Locker locker(_state_mutex);
            tabs_changed = _tabs_changed;
            hints_changed = _hints_changed;
            find_changed = _find_changed;
            copied_changed = _copied_changed;
            request = _request;
            _tabs_changed = _hints_changed = _find_changed = _copied_changed = false;
            _request = Popup::NONE;
            if (tabs_changed) {
                for (unsigned i = 0; i < _num_tabs; i++) {
                    bool const new_url = i >= _num_shown || _shown[i].url != _tabs[i].url || _shown[i].title != _tabs[i].title;
                    if (new_url)
                        _remember_visit(_tabs[i].url.string(), _tabs[i].title.string());
                }
                for (unsigned i = 0; i < _num_tabs; i++)
                    _shown[i] = _tabs[i];
                _num_shown = _num_tabs;
                _shown_active = _active_id;
            }
            link = _link;
            tip = _tip;
            copied = _copied;
            find_current = _find_current;
            find_total = _find_total;
            request_text = _request_text;
            request_default = _request_default;
            if (request == Popup::SELECT) {
                select_items = _request_items;
                select_count = _request_count;
                _request_items = nullptr;
            }
            request_x = _request_x;
            request_y = _request_y;
            request_width = _request_width;
            request_color = _request_color;
            request_multiple = _request_multiple;
            request_dialog = _request_dialog;
            request_menu = _request_menu;
        }
        {
            Locker locker(_page_mutex);
            frame = _frame_pending;
            _frame_pending = false;
        }

        if (frame)
            lv_obj_invalidate(_page);

        if (tabs_changed) {
            _rebuild_tabs();
            _update_toolbar();
        }
        if (hints_changed) {
            _hide(_status, !*link.string());
            if (*link.string()) {
                lv_label_set_text(_status, link.string());
                lv_obj_update_layout(_status);
                lv_obj_set_pos(_status, 0, int32_t(_size.h) - lv_obj_get_height(_status));
            }
            _hide(_tooltip, !*tip.string() || _popup != Popup::NONE);
            if (*tip.string())
                lv_label_set_text(_tooltip, tip.string());
            _update_pointer_hints();
        }
        if (find_changed) {
            if (find_total < 0)
                lv_label_set_text(_find_result, "");
            else if (find_total == 0)
                lv_label_set_text(_find_result, "No matches");
            else
                lv_label_set_text_fmt(_find_result, "%u of %d", find_current, find_total);
        }
        if (copied_changed)
            _report_clipboard(copied.string());

        switch (request) {
        case Popup::NONE:
            break;
        case Popup::MENU:
            _open_context_menu(request_menu);
            break;
        case Popup::DIALOG:
            _open_dialog(request_dialog, request_text.string(), request_default.string());
            break;
        case Popup::SELECT:
            _open_select(select_items, select_count, request_x, request_y, request_width);
            break;
        case Popup::COLOR:
            _open_color(request_color);
            break;
        case Popup::DATE:
            _open_date(request_default.string(), request_text.string());
            break;
        case Popup::FILES:
            _open_files(request_multiple);
            break;
        case Popup::NOTICE:
            _open_notice(request_text.string());
            break;
        }
    }

    // on the Hub's thread, with the state's mutex
    void _state_did_change() { Signal_transmitter(_state_cap).submit(); }

    void _request_popup(Popup popup)
    {
        _request = popup;
        _state_did_change();
    }

    static void* _thread_entry(void* argument)
    {
        static_cast<Browser_window*>(argument)->_run();
        return nullptr;
    }

    // the thread of the window: its session, LVGL, and the signals of both
    void _run()
    {
        lv_init();
        lv_log_register_print_cb(lvgl_log);
        lv_tick_set_cb(lvgl_tick);

        _gui.input.sigh(_receiver.manage(_input_context));
        _gui.info_sigh(_receiver.manage(_mode_context));
        _timer.sigh(_receiver.manage(_timer_context));
        _state_cap = _receiver.manage(_state_context);
        if (_clipboard_rom.constructed())
            _clipboard_rom->sigh(_receiver.manage(_clipboard_context));

        _handle_mode();
        _run_lvgl();

        for (;;) {
            Signal signal = _receiver.wait_for_signal();
            Signal_context* const context = signal.context();
            if (context == &_input_context)
                _handle_input();
            else if (context == &_mode_context)
                _handle_mode();
            else if (context == &_state_context)
                _handle_state();
            else if (context == &_clipboard_context)
                _handle_clipboard();
            if (_display)
                _run_lvgl();
        }
    }

public:
    Browser_window(Env& env, int argc, char** argv)
        : _env(env)
        , _argc(argc)
        , _argv(argv)
    {
        bool clipboard = false, pointer_shapes = false;
        Attached_rom_dataspace const config { env, "config" };
        config.node().with_optional_sub_node("ui", [&](Node const& ui) {
            _toolbar_height = ui.attribute_value("toolbar_height", _toolbar_height);
            _font_size = ui.attribute_value("font_size", _font_size);
            _tab_height = ui.attribute_value("tab_height", _toolbar_height * 3 / 4);
            _verbose = ui.attribute_value("verbose", false);
            _navigation_in_menu = ui.attribute_value("navigation", String<16>()) == "menu";
            _home_page = ui.attribute_value("home", String<1024>());
            clipboard = ui.attribute_value("clipboard", false);
            pointer_shapes = ui.attribute_value("pointer_shapes", false);
        });
        if (!config.node().has_sub_node("ui"))
            _tab_height = _toolbar_height * 3 / 4;

        if (clipboard) {
            _clipboard_reporter.construct(env, "clipboard", "clipboard");
            _clipboard_rom.construct(env, "clipboard");
            _attach_clipboard();
        }
        if (pointer_shapes) {
            _shape_report.construct(env, "shape", sizeof(Shape_report));
            _shape_ds.construct(env.rm(), _shape_report->dataspace());
        }
    }

    void start()
    {
        pthread_t thread;
        pthread_create(&thread, nullptr, _thread_entry, this);
    }

    /*
     * LadybirdGenode::Ui, called on the Hub's thread
     */

    void present(uint32_t const* pixels, int width, int height, size_t pitch) override
    {
        Locker locker(_page_mutex);
        if (!_page_buf)
            return;
        unsigned const w = min(unsigned(width), _page_w);
        unsigned const h = min(unsigned(height), _page_h);
        uint8_t* dst = reinterpret_cast<uint8_t*>(_page_buf);
        uint8_t const* src = reinterpret_cast<uint8_t const*>(pixels);
        for (unsigned y = 0; y < h; y++, dst += _page_w * 4, src += pitch)
            ::memcpy(dst, src, w * 4);
        if (!_frame_pending) {
            _frame_pending = true;
            Signal_transmitter(_state_cap).submit();
        }
    }

    void tab_added(unsigned id) override
    {
        Locker locker(_state_mutex);
        if (_num_tabs == MAX_TABS)
            return;
        _tabs[_num_tabs] = Tab {};
        _tabs[_num_tabs].id = id;
        _num_tabs++;
        _tabs_changed = true;
        _state_did_change();
    }

    void tab_removed(unsigned id) override
    {
        Locker locker(_state_mutex);
        for (unsigned i = 0; i < _num_tabs; i++) {
            if (_tabs[i].id != id)
                continue;
            for (unsigned j = i; j + 1 < _num_tabs; j++)
                _tabs[j] = _tabs[j + 1];
            _num_tabs--;
            break;
        }
        _tabs_changed = true;
        _state_did_change();
    }

    void tab_activated(unsigned id) override
    {
        Locker locker(_state_mutex);
        _active_id = id;
        _tabs_changed = true;
        _state_did_change();
    }

    void title_changed(unsigned id, char const* title) override
    {
        Locker locker(_state_mutex);
        if (Tab* tab = _tab(id)) {
            tab->title = title;
            _tabs_changed = true;
            _state_did_change();
        }
    }

    void url_changed(unsigned id, char const* url) override
    {
        Locker locker(_state_mutex);
        if (Tab* tab = _tab(id)) {
            tab->url = url;
            if (id == _active_id)
                log("ladybird: url ", tab->url);
            _tabs_changed = true;
            _state_did_change();
        }
    }

    void loading_changed(unsigned id, bool loading) override
    {
        Locker locker(_state_mutex);
        if (Tab* tab = _tab(id)) {
            if (tab->loading == loading)
                return;
            tab->loading = loading;
            if (id == _active_id)
                log("ladybird: ", loading ? "loading" : "loaded");
            _tabs_changed = true;
            _state_did_change();
        }
    }

    void navigation_changed(unsigned id, bool can_go_back, bool can_go_forward) override
    {
        Locker locker(_state_mutex);
        if (Tab* tab = _tab(id)) {
            if (tab->can_go_back == can_go_back && tab->can_go_forward == can_go_forward)
                return;
            tab->can_go_back = can_go_back;
            tab->can_go_forward = can_go_forward;
            _tabs_changed = true;
            _state_did_change();
        }
    }

    void favicon_changed(unsigned id, uint32_t const* pixels) override
    {
        Locker locker(_state_mutex);
        if (Tab* tab = _tab(id)) {
            tab->has_icon = pixels != nullptr;
            if (pixels)
                ::memcpy(tab->icon, pixels, sizeof(tab->icon));
            _tabs_changed = true;
            _state_did_change();
        }
    }

    void zoom_changed(unsigned id, int percent) override
    {
        Locker locker(_state_mutex);
        if (Tab* tab = _tab(id)) {
            if (tab->zoom == percent)
                return;
            tab->zoom = percent;
            _tabs_changed = true;
            _state_did_change();
        }
    }

    void link_hovered(char const* url) override
    {
        Locker locker(_state_mutex);
        _link = url ? url : "";
        _hints_changed = true;
        _state_did_change();
    }

    void tooltip_changed(char const* text) override
    {
        Locker locker(_state_mutex);
        _tip = text ? text : "";
        _hints_changed = true;
        _state_did_change();
    }

    void cursor_changed(Cursor cursor) override
    {
        Locker locker(_state_mutex);
        if (_page_cursor == cursor)
            return;
        _page_cursor = cursor;
        _hints_changed = true;
        _state_did_change();
    }

    void find_result(unsigned current, int total) override
    {
        Locker locker(_state_mutex);
        _find_current = current;
        _find_total = total;
        _find_changed = true;
        _state_did_change();
    }

    void show_dialog(DialogKind kind, char const* message, char const* default_text) override
    {
        Locker locker(_state_mutex);
        _request_dialog = kind;
        _request_text = message;
        _request_default = default_text;
        _request_popup(Popup::DIALOG);
    }

    void show_select(int x, int y, int min_width, SelectItem const* items, unsigned count) override
    {
        Locker locker(_state_mutex);
        free(_request_items);
        _request_items = static_cast<SelectItem*>(malloc(sizeof(SelectItem) * (count ? count : 1)));
        ::memcpy(static_cast<void*>(_request_items), items, sizeof(SelectItem) * count);
        _request_count = count;
        _request_x = x;
        _request_y = y;
        _request_width = min_width;
        _request_popup(Popup::SELECT);
    }

    void show_color_picker(uint32_t color) override
    {
        Locker locker(_state_mutex);
        _request_color = color;
        _request_popup(Popup::COLOR);
    }

    void show_date_picker(char const* type, char const* value) override
    {
        Locker locker(_state_mutex);
        _request_default = type;
        _request_text = value;
        _request_popup(Popup::DATE);
    }

    void show_file_picker(bool multiple) override
    {
        Locker locker(_state_mutex);
        _request_multiple = multiple;
        _request_popup(Popup::FILES);
    }

    void show_context_menu(ContextMenu const& menu) override
    {
        Locker locker(_state_mutex);
        _request_menu = menu;
        _request_popup(Popup::MENU);
    }

    void show_notice(char const* text) override
    {
        Locker locker(_state_mutex);
        _request_text = text;
        _request_popup(Popup::NOTICE);
    }

    void clipboard_changed(char const* text) override
    {
        Locker locker(_state_mutex);
        _copied = text;
        _copied_changed = true;
        _state_did_change();
    }
};

void ladybird_genode_create_window(Env& env, int argc, char** argv)
{
    static Browser_window window { env, argc, argv };
    window.start();
}
