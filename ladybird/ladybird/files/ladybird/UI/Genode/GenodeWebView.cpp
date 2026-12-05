/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The tabs of the browser on Genode: views of the Hub, as the terminal's is, that show their frames in the window of
// BrowserWindow.cpp and take their input from there (see Bridge.h). The tabs are the browser's platform UI (see
// WebView::Application::PlatformUI): what a page opens in a new tab or window becomes a tab too.

#include <AK/LexicalPath.h>
#include <AK/Queue.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Notifier.h>
#include <LibCore/Promise.h>
#include <LibCore/System.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Cursor.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/ColorPickerUpdateState.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/HTML/VisibilityState.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/URL.h>
#include <UI/Genode/Bridge.h>

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

namespace LadybirdGenode {

using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;
using Web::UIEvents::MouseButton;

static Ui* s_ui { nullptr };
static Web::DevicePixelSize s_page_size { 800, 600 };

// The events of the window, for the Hub's thread: a queue, and a pipe whose byte wakes the Hub's event loop.
static pthread_mutex_t s_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static Queue<UiEvent>* s_queue { nullptr };
static int s_wake_pipe[2] { -1, -1 };
static bool s_wake_pending { false };

void set_ui(Ui& ui, int page_width, int page_height)
{
    s_ui = &ui;
    s_page_size = { page_width, page_height };
}

void post_ui_event(UiEvent const& event)
{
    pthread_mutex_lock(&s_queue_mutex);
    if (!s_queue)
        s_queue = new Queue<UiEvent>;
    s_queue->enqueue(event);
    // before the tabs have the pipe, they take the events once they have (Tabs::start_taking_events)
    bool const wake = !s_wake_pending && s_wake_pipe[1] >= 0;
    if (wake)
        s_wake_pending = true;
    pthread_mutex_unlock(&s_queue_mutex);

    if (wake) {
        char byte = 1;
        (void)::write(s_wake_pipe[1], &byte, 1);
    }
}

// Genode's key codes are Linux' input codes.
static KeyCode key_code_of(unsigned code)
{
    switch (code) {
    case 1: return KeyCode::Key_Escape;
    case 2: return KeyCode::Key_1;
    case 3: return KeyCode::Key_2;
    case 4: return KeyCode::Key_3;
    case 5: return KeyCode::Key_4;
    case 6: return KeyCode::Key_5;
    case 7: return KeyCode::Key_6;
    case 8: return KeyCode::Key_7;
    case 9: return KeyCode::Key_8;
    case 10: return KeyCode::Key_9;
    case 11: return KeyCode::Key_0;
    case 12: return KeyCode::Key_Minus;
    case 13: return KeyCode::Key_Equal;
    case 14: return KeyCode::Key_Backspace;
    case 15: return KeyCode::Key_Tab;
    case 16: return KeyCode::Key_Q;
    case 17: return KeyCode::Key_W;
    case 18: return KeyCode::Key_E;
    case 19: return KeyCode::Key_R;
    case 20: return KeyCode::Key_T;
    case 21: return KeyCode::Key_Y;
    case 22: return KeyCode::Key_U;
    case 23: return KeyCode::Key_I;
    case 24: return KeyCode::Key_O;
    case 25: return KeyCode::Key_P;
    case 26: return KeyCode::Key_LeftBracket;
    case 27: return KeyCode::Key_RightBracket;
    case 28: return KeyCode::Key_Return;
    case 29: return KeyCode::Key_LeftControl;
    case 30: return KeyCode::Key_A;
    case 31: return KeyCode::Key_S;
    case 32: return KeyCode::Key_D;
    case 33: return KeyCode::Key_F;
    case 34: return KeyCode::Key_G;
    case 35: return KeyCode::Key_H;
    case 36: return KeyCode::Key_J;
    case 37: return KeyCode::Key_K;
    case 38: return KeyCode::Key_L;
    case 39: return KeyCode::Key_Semicolon;
    case 40: return KeyCode::Key_Apostrophe;
    case 41: return KeyCode::Key_Backtick;
    case 42: return KeyCode::Key_LeftShift;
    case 43: return KeyCode::Key_Backslash;
    case 44: return KeyCode::Key_Z;
    case 45: return KeyCode::Key_X;
    case 46: return KeyCode::Key_C;
    case 47: return KeyCode::Key_V;
    case 48: return KeyCode::Key_B;
    case 49: return KeyCode::Key_N;
    case 50: return KeyCode::Key_M;
    case 51: return KeyCode::Key_Comma;
    case 52: return KeyCode::Key_Period;
    case 53: return KeyCode::Key_Slash;
    case 54: return KeyCode::Key_RightShift;
    case 56: return KeyCode::Key_LeftAlt;
    case 57: return KeyCode::Key_Space;
    case 58: return KeyCode::Key_CapsLock;
    case 59: return KeyCode::Key_F1;
    case 60: return KeyCode::Key_F2;
    case 61: return KeyCode::Key_F3;
    case 62: return KeyCode::Key_F4;
    case 63: return KeyCode::Key_F5;
    case 64: return KeyCode::Key_F6;
    case 65: return KeyCode::Key_F7;
    case 66: return KeyCode::Key_F8;
    case 67: return KeyCode::Key_F9;
    case 68: return KeyCode::Key_F10;
    case 87: return KeyCode::Key_F11;
    case 88: return KeyCode::Key_F12;
    case 96: return KeyCode::Key_Return; // keypad enter
    case 97: return KeyCode::Key_RightControl;
    case 100: return KeyCode::Key_RightAlt;
    case 102: return KeyCode::Key_Home;
    case 103: return KeyCode::Key_Up;
    case 104: return KeyCode::Key_PageUp;
    case 105: return KeyCode::Key_Left;
    case 106: return KeyCode::Key_Right;
    case 107: return KeyCode::Key_End;
    case 108: return KeyCode::Key_Down;
    case 109: return KeyCode::Key_PageDown;
    case 110: return KeyCode::Key_Insert;
    case 111: return KeyCode::Key_Delete;
    case 125: return KeyCode::Key_LeftSuper;
    case 126: return KeyCode::Key_RightSuper;
    default: return KeyCode::Key_Invalid;
    }
}

// A string for the window, cut to its size where a character starts
static void copy_string(char* destination, size_t size, StringView source)
{
    size_t length = min(source.length(), size - 1);
    while (length && length < source.length() && (static_cast<u8>(source[length]) & 0xc0) == 0x80)
        length--;
    memcpy(destination, source.characters_without_null_termination(), length);
    destination[length] = 0;
}

static void copy_text(ByteString const& text)
{
    if (text.is_empty())
        return;
    WebView::Application::the().insert_clipboard_entry({ "text/plain"_string, text });
    if (s_ui)
        s_ui->clipboard_changed(text.characters());
}

// Tells the user when a download is done
class DownloadNotices final : public WebView::FileDownloaderObserver {
public:
    AK_ALLOC_WITH_KMALLOC;

private:
    virtual void download_updated(WebView::FileDownloader::Download const& download) override
    {
        using Status = WebView::FileDownloader::DownloadStatus;
        if (!s_ui || (download.status != Status::Completed && download.status != Status::Failed))
            return;
        auto text = download.status == Status::Completed
            ? ByteString::formatted("Downloaded {}", download.destination)
            : ByteString::formatted("The download of {} failed: {}", download.url, download.error.value_or("unknown error"_string));
        s_ui->show_notice(text.characters());
    }
};

class GenodeWebView;

class Tabs final : public WebView::Application::PlatformUI {
public:
    static Tabs& the()
    {
        static Tabs tabs;
        return tabs;
    }

    virtual ErrorOr<NonnullOwnPtr<WebView::HeadlessWebView>> create_view(Core::AnonymousBuffer theme) override;
    virtual Optional<WebView::ViewImplementation&> active_web_view() const override;
    virtual Optional<WebView::ViewImplementation&> open_blank_new_tab(Web::HTML::ActivateTab, WebView::ViewImplementation const*) const override;
    virtual void display_notice(StringView text) const override
    {
        if (s_ui)
            s_ui->show_notice(ByteString { text }.characters());
    }

    GenodeWebView& open_tab(Web::HTML::ActivateTab, Optional<WebView::CanonicalTraversable&> = {});
    void activate(GenodeWebView&);
    bool is_active(GenodeWebView const& view) const { return m_active == &view; }
    void did_close(GenodeWebView&);

    // The tab that asked for what the window shows over it (a dialog, a dropdown, a picker), which takes the answer
    void set_asking(GenodeWebView&, DialogKind = DialogKind::Alert);
    void set_before_unload(Function<void(bool)> on_complete) { m_before_unload = move(on_complete); }

private:
    Tabs() = default;

    void add(GenodeWebView&, Web::HTML::ActivateTab);
    GenodeWebView* find(unsigned tab_id);
    void start_taking_events();
    void take_events();
    void handle(UiEvent const&);
    void handle_answer(UiEvent const&);

    Core::AnonymousBuffer m_theme;
    Vector<GenodeWebView*> m_tabs;
    Vector<NonnullOwnPtr<GenodeWebView>> m_owned; // all but the first, which the application owns
    GenodeWebView* m_active { nullptr };
    WeakPtr<GenodeWebView> m_asking;
    DialogKind m_dialog_kind { DialogKind::Alert };
    Function<void(bool)> m_before_unload;
    RefPtr<Core::Notifier> m_wake_notifier;
    OwnPtr<DownloadNotices> m_download_notices;
};

class GenodeWebView final : public WebView::HeadlessWebView {
public:
    static NonnullOwnPtr<GenodeWebView> create(Core::AnonymousBuffer theme, Optional<WebView::CanonicalTraversable&> traversable)
    {
        auto view = adopt_own(*new GenodeWebView(move(theme), s_page_size));
        view->initialize_tab(Web::HTML::VisibilityState::Hidden, traversable);
        view->set_presents_from_cpu_memory(true);
        return view;
    }

    unsigned tab_id() const { return m_tab_id; }

    // What the window shows of the tab, once it is the active one
    void report_all()
    {
        if (!s_ui)
            return;
        s_ui->title_changed(m_tab_id, m_title.characters());
        s_ui->url_changed(m_tab_id, m_url.characters());
        s_ui->loading_changed(m_tab_id, m_loading);
        report_navigation();
        report_zoom();
        s_ui->link_hovered(nullptr);
        s_ui->tooltip_changed(nullptr);
        s_ui->cursor_changed(Cursor::Arrow);
        flush_frame();
    }

    void report_zoom()
    {
        if (s_ui)
            s_ui->zoom_changed(m_tab_id, static_cast<int>(zoom_level() * 100 + 0.5));
    }

    void handle_input(UiEvent const&);
    void do_action(Action);

    using HeadlessWebView::reset_viewport_size;

private:
    GenodeWebView(Core::AnonymousBuffer theme, Web::DevicePixelSize viewport_size)
        : HeadlessWebView(move(theme), viewport_size)
        , m_tab_id(s_next_tab_id++)
    {
        // The ratio of the command line (--device-pixel-ratio), e.g. for the dense screen of a phone, as the view of the
        // terminal takes it
        m_device_pixel_ratio = WebView::Application::browser_options().device_pixel_ratio;

        on_title_change = [this](Utf16String const& title) {
            m_title = title.to_utf8().to_byte_string();
            if (s_ui)
                s_ui->title_changed(m_tab_id, m_title.characters());
            report_navigation();
        };
        on_url_change = [this](URL::URL const& url) {
            m_url = url.serialize().to_byte_string();
            if (s_ui)
                s_ui->url_changed(m_tab_id, m_url.characters());
            report_navigation();
        };
        on_loading_state_change = [this](bool loading) {
            m_loading = loading;
            if (s_ui)
                s_ui->loading_changed(m_tab_id, loading);
            report_navigation();
        };
        on_favicon_change = [this](Optional<Gfx::Bitmap const&> bitmap) {
            if (!s_ui)
                return;
            if (!bitmap.has_value() || bitmap->width() <= 0 || bitmap->height() <= 0) {
                s_ui->favicon_changed(m_tab_id, nullptr);
                return;
            }
            u32 pixels[FAVICON_SIZE * FAVICON_SIZE];
            for (int y = 0; y < FAVICON_SIZE; y++)
                for (int x = 0; x < FAVICON_SIZE; x++)
                    pixels[y * FAVICON_SIZE + x] = bitmap->get_pixel(x * bitmap->width() / FAVICON_SIZE, y * bitmap->height() / FAVICON_SIZE).value();
            s_ui->favicon_changed(m_tab_id, pixels);
        };

        // what a page opens in a new window is a tab
        on_new_web_view = [](Web::HTML::ActivateTab activate_tab, Web::HTML::WebViewHints, WebView::CanonicalTraversable& traversable) {
            return Tabs::the().open_tab(activate_tab, traversable).handle();
        };
        on_activate_tab = [this] { Tabs::the().activate(*this); };
        on_close = [this] { Tabs::the().did_close(*this); };

        on_link_hover = [this](URL::URL const& url) {
            if (s_ui && Tabs::the().is_active(*this))
                s_ui->link_hovered(url.serialize().to_byte_string().characters());
        };
        on_link_unhover = [this] {
            if (s_ui && Tabs::the().is_active(*this))
                s_ui->link_hovered(nullptr);
        };
        on_enter_tooltip_area = [this](ByteString const& tooltip) {
            if (s_ui && Tabs::the().is_active(*this))
                s_ui->tooltip_changed(tooltip.characters());
        };
        on_leave_tooltip_area = [this] {
            if (s_ui && Tabs::the().is_active(*this))
                s_ui->tooltip_changed(nullptr);
        };
        on_cursor_change = [this](Gfx::Cursor const& cursor) {
            if (!s_ui || !Tabs::the().is_active(*this))
                return;
            Cursor shape = Cursor::Arrow;
            if (auto const* standard = cursor.get_pointer<Gfx::StandardCursor>()) {
                switch (*standard) {
                case Gfx::StandardCursor::Hand:
                    shape = Cursor::Hand;
                    break;
                case Gfx::StandardCursor::IBeam:
                    shape = Cursor::IBeam;
                    break;
                case Gfx::StandardCursor::Hidden:
                    shape = Cursor::Hidden;
                    break;
                default:
                    break;
                }
            }
            s_ui->cursor_changed(shape);
        };
        on_find_in_page = [this](size_t current_match_index, Optional<size_t> const& total_match_count) {
            if (s_ui && Tabs::the().is_active(*this))
                s_ui->find_result(static_cast<unsigned>(current_match_index) + 1, total_match_count.has_value() ? static_cast<int>(*total_match_count) : -1);
        };

        // the window asks the user
        on_request_alert = [this](Utf16String const& message) {
            ask(DialogKind::Alert, message, {});
        };
        on_request_confirm = [this](Utf16String const& message) {
            ask(DialogKind::Confirm, message, {});
        };
        on_request_prompt = [this](Utf16String const& message, Utf16String const& default_) {
            ask(DialogKind::Prompt, message, default_);
        };
        on_request_before_unload = [this](String const&, Function<void(bool)> on_complete) {
            Tabs::the().set_before_unload(move(on_complete));
            ask(DialogKind::BeforeUnload, Utf16String::from_utf8("This page asks you to confirm that you want to leave. Changes you made may not be saved."sv), {});
        };
        on_request_select_dropdown = [this](Gfx::IntPoint position, i32 minimum_width, Vector<Web::HTML::SelectItem> items) {
            Vector<SelectItem> entries;
            auto add_option = [&](Web::HTML::SelectItemOption const& option, bool in_group) {
                SelectItem entry;
                entry.id = option.id;
                entry.selected = option.selected;
                entry.disabled = option.disabled;
                auto label = option.label.to_utf8().to_byte_string();
                copy_string(entry.label, sizeof(entry.label), ByteString::formatted("{}{}", in_group ? "    " : "", label));
                entries.append(entry);
            };
            for (auto const& item : items) {
                item.visit(
                    [&](Web::HTML::SelectItemOption const& option) { add_option(option, false); },
                    [&](Web::HTML::SelectItemOptionGroup const& group) {
                        SelectItem entry;
                        entry.kind = SelectItem::Kind::Group;
                        auto label = group.label.to_utf8();
                        copy_string(entry.label, sizeof(entry.label), label.bytes_as_string_view());
                        entries.append(entry);
                        for (auto const& option : group.items)
                            add_option(option, true);
                    },
                    [&](Web::HTML::SelectItemSeparator const&) {
                        SelectItem entry;
                        entry.kind = SelectItem::Kind::Separator;
                        entries.append(entry);
                    });
            }
            Tabs::the().activate(*this);
            Tabs::the().set_asking(*this);
            if (s_ui)
                s_ui->show_select(position.x(), position.y(), minimum_width, entries.data(), static_cast<unsigned>(entries.size()));
        };
        on_request_color_picker = [this](Color current) {
            Tabs::the().activate(*this);
            Tabs::the().set_asking(*this);
            if (s_ui)
                s_ui->show_color_picker(current.value() & 0xffffff);
        };
        on_request_date_picker = [this](Utf16String const& type, Utf16String const& value, Utf16String const&, Utf16String const&) {
            Tabs::the().activate(*this);
            Tabs::the().set_asking(*this);
            if (s_ui)
                s_ui->show_date_picker(type.to_utf8().to_byte_string().characters(), value.to_utf8().to_byte_string().characters());
        };
        on_request_file_picker = [this](Web::HTML::FileFilter const&, Web::HTML::AllowMultipleFiles multiple) {
            Tabs::the().activate(*this);
            Tabs::the().set_asking(*this);
            if (s_ui)
                s_ui->show_file_picker(multiple == Web::HTML::AllowMultipleFiles::Yes);
        };
    }

    void ask(DialogKind kind, Utf16String const& message, Utf16String const& default_text)
    {
        Tabs::the().activate(*this);
        Tabs::the().set_asking(*this, kind);
        if (s_ui)
            s_ui->show_dialog(kind, message.to_utf8().to_byte_string().characters(), default_text.to_utf8().to_byte_string().characters());
    }

    // the history's state, e.g. whether there is a page to go back to
    virtual void did_change_state() override { report_navigation(); }

    void report_navigation()
    {
        if (s_ui)
            s_ui->navigation_changed(m_tab_id, can_navigate_back(), can_navigate_forward());
    }

    // what a page opens in a new tab
    virtual WebView::ViewImplementation* create_view_for_new_tab_or_window(WebView::IsPrivate) override
    {
        return &Tabs::the().open_tab(Web::HTML::ActivateTab::Yes);
    }

    virtual void did_request_context_menu(WebView::ContextMenuRequest request) override
    {
        if (!s_ui)
            return;
        ContextMenu menu;
        menu.x = request.widget_position.x();
        menu.y = request.widget_position.y();
        menu.editable = request.is_editable;
        menu.has_selection = request.selected_text.has_value();
        menu.can_go_back = can_navigate_back();
        menu.can_go_forward = can_navigate_forward();
        if (request.link_navigation.has_value()) {
            menu.link = true;
            auto url = request.link_navigation->url.serialize();
            copy_string(menu.link_url, sizeof(menu.link_url), url.bytes_as_string_view());
        }
        menu.image = request.kind == WebView::ContextMenuKind::Image && request.navigation.has_value();
        m_context_menu = move(request);
        s_ui->show_context_menu(menu);
    }

    // what a page copies goes to Genode's clipboard too
    virtual void insert_clipboard_item(Web::Clipboard::SystemClipboardItem item) override
    {
        for (auto const& representation : item.system_clipboard_representations) {
            if (representation.name != "text/plain"sv)
                continue;
            if (auto const* data = representation.data.get_pointer<ByteString>(); data && s_ui)
                s_ui->clipboard_changed(data->characters());
        }
        HeadlessWebView::insert_clipboard_item(move(item));
    }

public:
    void flush_frame()
    {
        if (!Tabs::the().is_active(*this) || !s_ui)
            return;
        auto frame = backing_stores().displayed_frame();
        if (!frame.has_value() || !frame->shared_image_buffer)
            return;
        auto bitmap = frame->shared_image_buffer->bitmap_if_present();
        if (!bitmap)
            return;
        s_ui->present(reinterpret_cast<uint32_t const*>(bitmap->scanline_u8(0)), bitmap->width(), bitmap->height(), bitmap->pitch());
    }

private:
    virtual void did_accept_presented_backing_store(i32, Gfx::IntRect) override
    {
        if (m_frame_flush_scheduled || !Tabs::the().is_active(*this))
            return;
        m_frame_flush_scheduled = true;
        Core::deferred_invoke([weak_this = make_weak_ptr<GenodeWebView>()] {
            if (!weak_this)
                return;
            weak_this->m_frame_flush_scheduled = false;
            weak_this->flush_frame();
        });
    }

    static Web::MouseEvent mouse_event(Web::MouseEvent::Type type, UiEvent const& event, unsigned button)
    {
        Web::MouseEvent mouse {};
        mouse.type = type;
        mouse.position = Gfx::IntPoint { event.x, event.y }.to_type<Web::DevicePixels>();
        mouse.screen_position = mouse.position;
        mouse.button = static_cast<MouseButton>(button);
        mouse.buttons = static_cast<MouseButton>(event.buttons);
        mouse.modifiers = static_cast<KeyModifier>(event.modifiers);
        return mouse;
    }

    void open_in_new_tab(Optional<Web::HTML::PreparedNavigationDescriptor> const& navigation)
    {
        if (navigation.has_value())
            Tabs::the().open_tab(Web::HTML::ActivateTab::No).load(*navigation);
    }

    static inline unsigned s_next_tab_id { 1 };

    unsigned const m_tab_id;
    ByteString m_title { "New Tab"sv };
    ByteString m_url;
    bool m_loading { false };
    bool m_frame_flush_scheduled { false };
    Optional<WebView::ContextMenuRequest> m_context_menu;
    int m_click_count { 0 };
    unsigned m_last_click_button { 0 };
    Gfx::IntPoint m_last_click_position;
    MonotonicTime m_last_click_time { MonotonicTime::now_coarse() };
};

void GenodeWebView::handle_input(UiEvent const& event)
{
    switch (event.type) {
    case UiEvent::Type::MouseMove:
        enqueue_input_event(mouse_event(Web::MouseEvent::Type::MouseMove, event, 0));
        break;
    case UiEvent::Type::MouseDown: {
        auto now = MonotonicTime::now();
        Gfx::IntPoint position { event.x, event.y };
        bool const repeated = event.button == m_last_click_button
            && (now - m_last_click_time) < AK::Duration::from_milliseconds(500)
            && abs(position.x() - m_last_click_position.x()) <= 4
            && abs(position.y() - m_last_click_position.y()) <= 4;
        m_click_count = repeated ? m_click_count + 1 : 1;
        m_last_click_time = now;
        m_last_click_position = position;
        m_last_click_button = event.button;
        auto mouse = mouse_event(Web::MouseEvent::Type::MouseDown, event, event.button);
        mouse.click_count = m_click_count;
        enqueue_input_event(move(mouse));
        break;
    }
    case UiEvent::Type::MouseUp: {
        auto mouse = mouse_event(Web::MouseEvent::Type::MouseUp, event, event.button);
        mouse.click_count = m_click_count;
        enqueue_input_event(move(mouse));
        break;
    }
    case UiEvent::Type::Wheel: {
        auto mouse = mouse_event(Web::MouseEvent::Type::MouseWheel, event, 0);
        mouse.wheel_delta_x = event.wheel_x;
        mouse.wheel_delta_y = event.wheel_y;
        mouse.wheel_tick_120ths_x = Web::wheel_tick_120ths_from_pixel_delta(mouse.wheel_delta_x, Web::WheelDeltaPrecision::Discrete);
        mouse.wheel_tick_120ths_y = Web::wheel_tick_120ths_from_pixel_delta(mouse.wheel_delta_y, Web::WheelDeltaPrecision::Discrete);
        enqueue_input_event(move(mouse));
        break;
    }
    case UiEvent::Type::KeyDown:
    case UiEvent::Type::KeyUp: {
        Web::KeyEvent key {};
        key.type = event.type == UiEvent::Type::KeyDown ? Web::KeyEvent::Type::KeyDown : Web::KeyEvent::Type::KeyUp;
        key.key = key_code_of(event.keycode);
        key.modifiers = static_cast<KeyModifier>(event.modifiers);
        key.code_point = event.code_point;
        bool const shortcut = event.modifiers & (KeyModifier::Mod_Ctrl | KeyModifier::Mod_Alt | KeyModifier::Mod_Super);
        key.should_insert_text = key.type == Web::KeyEvent::Type::KeyDown && event.code_point >= 0x20 && event.code_point != 0x7f && !shortcut;
        enqueue_input_event(move(key));
        break;
    }
    case UiEvent::Type::Load: {
        auto url = WebView::sanitize_url(StringView { event.text, strlen(event.text) }, WebView::Application::settings().search_engine_settings().engine);
        if (url.has_value())
            load_from_browser_ui(*url);
        break;
    }
    case UiEvent::Type::Back:
        traverse_the_history_by_delta(-1);
        break;
    case UiEvent::Type::Forward:
        traverse_the_history_by_delta(1);
        break;
    case UiEvent::Type::Reload:
        reload();
        break;
    case UiEvent::Type::Home: {
        auto url = event.text[0]
            ? WebView::sanitize_url(StringView { event.text, strlen(event.text) }, WebView::Application::settings().search_engine_settings().engine)
            : Optional<URL::URL> { WebView::Application::settings().new_tab_page_url() };
        if (url.has_value())
            load_from_browser_ui(*url);
        break;
    }
    case UiEvent::Type::Find:
        if (event.text[0])
            find_in_page(Utf16String::from_utf8(StringView { event.text, strlen(event.text) }));
        else
            find_in_page_end();
        break;
    case UiEvent::Type::FindNext:
        find_in_page_next_match();
        break;
    case UiEvent::Type::FindPrevious:
        find_in_page_previous_match();
        break;
    case UiEvent::Type::DoAction:
        do_action(event.action);
        break;
    default:
        break;
    }
}

void GenodeWebView::do_action(Action action)
{
    auto open_url = [](StringView text) {
        if (auto url = URL::Parser::basic_parse(text); url.has_value())
            Tabs::the().open_tab(Web::HTML::ActivateTab::Yes).load_from_browser_ui(*url);
    };

    switch (action) {
    case Action::Copy:
        selected_text()->when_resolved([](ByteString const& text) { copy_text(text); });
        break;
    case Action::Cut:
        cut_selected_text()->when_resolved([](ByteString const& text) { copy_text(text); });
        break;
    case Action::Paste:
        paste_from_clipboard(Web::Clipboard::PasteMode::AllMimeTypes);
        break;
    case Action::SelectAll:
        select_all();
        break;
    case Action::ViewSource:
        if (can_view_source())
            get_source();
        break;
    case Action::ZoomIn:
        zoom_in();
        report_zoom();
        break;
    case Action::ZoomOut:
        zoom_out();
        report_zoom();
        break;
    case Action::ZoomReset:
        reset_zoom();
        report_zoom();
        break;
    case Action::OpenSettings:
        open_url("about:settings"sv);
        break;
    case Action::OpenAbout:
        open_url("about:version"sv);
        break;
    case Action::OpenLinkInNewTab:
        if (m_context_menu.has_value())
            open_in_new_tab(m_context_menu->link_navigation);
        break;
    case Action::CopyLink:
        if (m_context_menu.has_value() && m_context_menu->link_navigation.has_value())
            copy_text(WebView::url_text_to_copy(m_context_menu->link_navigation->url));
        break;
    case Action::OpenImageInNewTab:
        if (m_context_menu.has_value())
            open_in_new_tab(m_context_menu->navigation);
        break;
    case Action::CopyImageAddress:
        if (m_context_menu.has_value() && m_context_menu->navigation.has_value())
            copy_text(WebView::url_text_to_copy(m_context_menu->navigation->url));
        break;
    }
}

ErrorOr<NonnullOwnPtr<WebView::HeadlessWebView>> Tabs::create_view(Core::AnonymousBuffer theme)
{
    m_theme = theme;
    m_download_notices = make<DownloadNotices>();
    auto view = GenodeWebView::create(move(theme), {});
    add(*view, Web::HTML::ActivateTab::Yes);
    start_taking_events();
    return view;
}

Optional<WebView::ViewImplementation&> Tabs::active_web_view() const
{
    if (!m_active)
        return {};
    return *m_active;
}

Optional<WebView::ViewImplementation&> Tabs::open_blank_new_tab(Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const*) const
{
    return const_cast<Tabs&>(*this).open_tab(activate_tab);
}

GenodeWebView& Tabs::open_tab(Web::HTML::ActivateTab activate_tab, Optional<WebView::CanonicalTraversable&> traversable)
{
    auto view = GenodeWebView::create(m_theme, traversable);
    auto& tab = *view;
    m_owned.append(move(view));
    add(tab, activate_tab);
    return tab;
}

void Tabs::add(GenodeWebView& view, Web::HTML::ActivateTab activate_tab)
{
    m_tabs.append(&view);
    if (s_ui)
        s_ui->tab_added(view.tab_id());
    if (activate_tab == Web::HTML::ActivateTab::Yes || !m_active)
        activate(view);
    else
        view.report_all();
}

void Tabs::activate(GenodeWebView& view)
{
    if (m_active == &view)
        return;
    if (m_active) {
        m_active->find_in_page_end();
        m_active->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    }
    m_active = &view;
    view.set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    if (s_ui)
        s_ui->tab_activated(view.tab_id());
    view.report_all();
}

void Tabs::did_close(GenodeWebView& view)
{
    auto index = m_tabs.find_first_index(&view);
    if (!index.has_value())
        return;
    m_tabs.remove(*index);
    if (s_ui)
        s_ui->tab_removed(view.tab_id());

    if (m_tabs.is_empty()) {
        // The browser has no window to close: the last tab gives way to a new one, as on a phone
        m_active = nullptr;
        Core::deferred_invoke([this] {
            if (!m_tabs.is_empty())
                return;
            open_tab(Web::HTML::ActivateTab::Yes).load_from_browser_ui(WebView::Application::settings().new_tab_page_url());
        });
    } else if (m_active == &view) {
        m_active = nullptr;
        activate(*m_tabs[min(*index, m_tabs.size() - 1)]);
    }

    // the view goes once it has returned
    Core::deferred_invoke([this, pointer = &view] {
        m_owned.remove_first_matching([pointer](auto const& owned) { return owned.ptr() == pointer; });
    });
}

GenodeWebView* Tabs::find(unsigned tab_id)
{
    for (auto* tab : m_tabs) {
        if (tab->tab_id() == tab_id)
            return tab;
    }
    return nullptr;
}

void Tabs::set_asking(GenodeWebView& view, DialogKind kind)
{
    m_asking = view.make_weak_ptr<GenodeWebView>();
    m_dialog_kind = kind;
}

void Tabs::start_taking_events()
{
    if (::pipe(s_wake_pipe) < 0) {
        warnln("Ladybird: no pipe for the events of the window");
        return;
    }
    ::fcntl(s_wake_pipe[0], F_SETFL, O_NONBLOCK);
    m_wake_notifier = Core::Notifier::construct(s_wake_pipe[0], Core::NotificationType::Read);
    m_wake_notifier->on_activation = [this] { take_events(); };

    // what the window posted before
    Core::deferred_invoke([this] { take_events(); });
}

void Tabs::take_events()
{
    char bytes[16];
    (void)::read(s_wake_pipe[0], bytes, sizeof(bytes));

    for (;;) {
        pthread_mutex_lock(&s_queue_mutex);
        if (!s_queue || s_queue->is_empty()) {
            s_wake_pending = false;
            pthread_mutex_unlock(&s_queue_mutex);
            return;
        }
        auto event = s_queue->dequeue();
        pthread_mutex_unlock(&s_queue_mutex);
        handle(event);
    }
}

void Tabs::handle(UiEvent const& event)
{
    switch (event.type) {
    case UiEvent::Type::Resize:
        if (event.x <= 0 || event.y <= 0)
            return;
        s_page_size = { event.x, event.y };
        for (auto* tab : m_tabs)
            tab->reset_viewport_size(s_page_size);
        return;
    case UiEvent::Type::NewTab: {
        auto& tab = open_tab(Web::HTML::ActivateTab::Yes);
        auto url = event.text[0]
            ? WebView::sanitize_url(StringView { event.text, strlen(event.text) }, WebView::Application::settings().search_engine_settings().engine)
            : Optional<URL::URL> { WebView::Application::settings().new_tab_page_url() };
        if (url.has_value())
            tab.load_from_browser_ui(*url);
        return;
    }
    case UiEvent::Type::CloseTab:
        if (auto* tab = find(event.tab))
            tab->request_close();
        return;
    case UiEvent::Type::ActivateTab:
        if (auto* tab = find(event.tab))
            activate(*tab);
        return;
    case UiEvent::Type::DialogClosed:
    case UiEvent::Type::SelectClosed:
    case UiEvent::Type::ColorClosed:
    case UiEvent::Type::DateClosed:
    case UiEvent::Type::FilesClosed:
        handle_answer(event);
        return;
    case UiEvent::Type::Clipboard:
        WebView::Application::the().set_clipboard_text(MUST(String::from_utf8(StringView { event.text, strlen(event.text) })));
        return;
    default:
        if (m_active)
            m_active->handle_input(event);
        return;
    }
}

void Tabs::handle_answer(UiEvent const& event)
{
    auto* view = m_asking.ptr();
    m_asking = nullptr;
    if (!view)
        return;
    auto text = StringView { event.text, strlen(event.text) };

    switch (event.type) {
    case UiEvent::Type::DialogClosed:
        switch (m_dialog_kind) {
        case DialogKind::Alert:
            view->alert_closed();
            break;
        case DialogKind::Confirm:
            view->confirm_closed(event.accepted);
            break;
        case DialogKind::Prompt:
            view->prompt_closed(event.accepted ? Optional<Utf16String> { Utf16String::from_utf8(text) } : Optional<Utf16String> {});
            break;
        case DialogKind::BeforeUnload:
            if (auto on_complete = move(m_before_unload))
                on_complete(event.accepted);
            break;
        }
        break;
    case UiEvent::Type::SelectClosed:
        view->select_dropdown_closed(event.accepted ? Optional<u32> { event.item } : Optional<u32> {});
        break;
    case UiEvent::Type::ColorClosed:
        view->color_picker_update(event.accepted ? Optional<Color> { Color::from_bgrx(event.color) } : Optional<Color> {}, Web::HTML::ColorPickerUpdateState::Closed);
        break;
    case UiEvent::Type::DateClosed:
        view->date_picker_closed(event.accepted ? Optional<Utf16String> { Utf16String::from_utf8(text) } : Optional<Utf16String> {});
        break;
    case UiEvent::Type::FilesClosed: {
        Vector<Web::HTML::SelectedFile> files;
        if (event.accepted) {
            for (auto path : text.split_view('\n')) {
                auto file = Core::File::open(path, Core::File::OpenMode::Read);
                if (file.is_error()) {
                    warnln("Ladybird: cannot open {}: {}", path, file.error());
                    continue;
                }
                auto contents = file.value()->read_until_eof();
                if (contents.is_error())
                    continue;
                files.empend(Utf16String::from_utf8(LexicalPath::basename(path)), contents.release_value());
            }
        }
        view->file_picker_closed(move(files));
        break;
    }
    default:
        break;
    }
}

void install_platform_ui();

void install_platform_ui()
{
    WebView::Application::set_platform_ui(Tabs::the());
}

}
