/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// Between the window of the browser (BrowserWindow.cpp: Genode's GUI session and LVGL, on a thread of its own)
// and its tabs (GenodeWebView.cpp: Ladybird's views, on the thread of the Hub). Neither Genode's nor Ladybird's
// types cross it, as the two do not mix in one translation unit.

#include <stddef.h>
#include <stdint.h>

namespace LadybirdGenode {

// What the user does with a page, from the window's menus and keys
enum class Action : uint8_t {
    Copy,
    Cut,
    Paste,
    SelectAll,
    ViewSource,
    ZoomIn,
    ZoomOut,
    ZoomReset,
    OpenSettings,
    OpenAbout,
    // the link, or the image, of the last context menu
    OpenLinkInNewTab,
    CopyLink,
    OpenImageInNewTab,
    CopyImageAddress,
};

struct UiEvent {
    enum class Type : uint8_t {
        MouseMove,
        MouseDown,
        MouseUp,
        Wheel,
        KeyDown,
        KeyUp,
        Load,
        Back,
        Forward,
        Reload,
        Home,          // text: the home page, or empty for the new tab page of the settings
        Resize,
        NewTab,        // text: the URL to load, or empty
        CloseTab,      // tab
        ActivateTab,   // tab
        DialogClosed,  // accepted, text of a prompt
        SelectClosed,  // accepted, item
        ColorClosed,   // accepted, color
        DateClosed,    // accepted, text
        FilesClosed,   // accepted, text: the paths, one per line
        Find,          // text, empty ends the search
        FindNext,
        FindPrevious,
        DoAction,      // action
        Clipboard,     // text: what Genode's clipboard has
    };

    Type type { Type::MouseMove };
    int x { 0 }, y { 0 };          // position in the page, the size of the page for Resize
    unsigned button { 0 };         // the button that changed, Web::UIEvents::MouseButton
    unsigned buttons { 0 };        // the buttons held
    unsigned modifiers { 0 };      // Web::UIEvents::KeyModifier
    int wheel_x { 0 }, wheel_y { 0 }; // in pixels
    unsigned keycode { 0 };        // Genode's (Linux') key code
    uint32_t code_point { 0 };     // the character of a key, or 0
    unsigned tab { 0 };
    bool accepted { false };
    uint32_t item { 0 };           // the ID of an item of a select element
    uint32_t color { 0 };          // 0xRRGGBB
    Action action { Action::Copy };
    char text[2048] {};            // the location bar's for Load
};

// Called by the window, on its thread, the tabs take the events on their own.
void post_ui_event(UiEvent const&);

enum class DialogKind : uint8_t {
    Alert,
    Confirm,
    Prompt,
    BeforeUnload,
};

// What a context menu is for. The window offers what fits.
struct ContextMenu {
    int x { 0 }, y { 0 };          // in the page
    bool editable { false };
    bool has_selection { false };
    bool can_go_back { false }, can_go_forward { false };
    bool link { false }, image { false };
    char link_url[1024] {};
};

// An entry of a select element's dropdown
struct SelectItem {
    enum class Kind : uint8_t {
        Option,
        Group,
        Separator,
    };
    Kind kind { Kind::Option };
    uint32_t id { 0 };
    bool selected { false };
    bool disabled { false };
    char label[128] {};
};

// The pointer's shape over the page
enum class Cursor : uint8_t {
    Arrow,
    Hand,
    IBeam,
    Hidden,
};

static constexpr int FAVICON_SIZE = 16;

// What the tabs tell the window, called on the Hub's thread
struct Ui {
    // The pixels (B, G, R, A in memory) of the active tab's frame, a pitch in bytes between lines
    virtual void present(uint32_t const* pixels, int width, int height, size_t pitch) = 0;

    virtual void tab_added(unsigned tab) = 0;  // at the end
    virtual void tab_removed(unsigned tab) = 0;
    virtual void tab_activated(unsigned tab) = 0;
    virtual void title_changed(unsigned tab, char const* title) = 0;
    virtual void url_changed(unsigned tab, char const* url) = 0;
    virtual void loading_changed(unsigned tab, bool loading) = 0;
    virtual void navigation_changed(unsigned tab, bool can_go_back, bool can_go_forward) = 0;
    // FAVICON_SIZE squared pixels, 0xAARRGGBB, or none
    virtual void favicon_changed(unsigned tab, uint32_t const* pixels) = 0;
    virtual void zoom_changed(unsigned tab, int percent) = 0;

    // of the active tab
    virtual void link_hovered(char const* url) = 0; // none for nullptr
    virtual void tooltip_changed(char const* text) = 0; // none for nullptr
    virtual void cursor_changed(Cursor) = 0;
    virtual void find_result(unsigned current, int total) = 0; // total -1 while unknown
    virtual void show_dialog(DialogKind, char const* message, char const* default_text) = 0;
    virtual void show_select(int x, int y, int min_width, SelectItem const* items, unsigned count) = 0;
    virtual void show_color_picker(uint32_t color) = 0;
    virtual void show_date_picker(char const* type, char const* value) = 0;
    virtual void show_file_picker(bool multiple) = 0;
    virtual void show_context_menu(ContextMenu const&) = 0;

    // what the browser copied
    virtual void clipboard_changed(char const* text) = 0;

    // what the browser tells the user, e.g. that a download is done
    virtual void show_notice(char const* text) = 0;

protected:
    ~Ui() = default;
};

// Set by the window before the browser starts
void set_ui(Ui&, int page_width, int page_height);

// Starts the browser (the Hub on a thread of its own), which ends the component when it ends.
int start_browser(int argc, char** argv);

}
