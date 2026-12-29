#include "window/main_window/shortcuts_dialog.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

#include <glib/gi18n.h>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

#include "cirruskit/cirrus_controls.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

namespace {

struct ShortcutSpec {
    const char* label;
    std::vector<const char*> primary_keys;
    std::vector<const char*> alt_keys;
    const char* keywords;
};

struct SectionSpec {
    const char* title;
    std::vector<ShortcutSpec> items;
};

struct RowEntry {
    GtkWidget* row_widget = nullptr;
    GtkWidget* separator_above = nullptr;
    std::string search_haystack;
};

struct SectionEntry {
    GtkWidget* section_container = nullptr;
    std::vector<RowEntry> rows;
};

struct ShortcutsDialogCppData {
    std::vector<SectionEntry> sections;
};

struct ParentDialogRef {
    GWeakRef weak;

    ParentDialogRef() { g_weak_ref_init(&weak, nullptr); }
    ~ParentDialogRef() { g_weak_ref_clear(&weak); }
};

std::string
to_lower_ascii(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::vector<std::string>
split_tokens(const std::string& text)
{
    std::vector<std::string> tokens;
    std::string current;
    for (unsigned char ch : text) {
        if (std::isspace(ch)) {
            if (!current.empty()) {
                tokens.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    if (!current.empty()) {
        tokens.push_back(std::move(current));
    }
    return tokens;
}

std::string
build_search_haystack(const char* section_title, const ShortcutSpec& spec)
{
    std::string combined;
    combined.reserve(128);
    if (section_title) {
        combined += section_title;
        combined.push_back(' ');
    }
    if (spec.label) {
        combined += spec.label;
        combined.push_back(' ');
    }
    for (const char* key : spec.primary_keys) {
        if (key) {
            combined += key;
            combined.push_back(' ');
        }
    }
    for (const char* key : spec.alt_keys) {
        if (key) {
            combined += key;
            combined.push_back(' ');
        }
    }
    if (spec.keywords) {
        combined += spec.keywords;
    }
    return to_lower_ascii(combined);
}

const std::vector<SectionSpec>&
get_shortcut_sections()
{
    static const std::vector<SectionSpec> sections = {
        {
            "Navigation",
            {
                { "Back", {"Alt", "←"}, {"Ctrl", "["}, "previous history navigate" },
                { "Forward", {"Alt", "→"}, {"Ctrl", "]"}, "next history navigate" },
                { "Reload Page", {"Ctrl", "R"}, {"F5"}, "refresh" },
                { "Hard Reload (Bypass Cache)", {"Ctrl", "Shift", "R"}, {"Ctrl", "F5"}, "force refresh cache" },
                { "Reload All Tabs", {"Ctrl", "Alt", "R"}, {}, "refresh window" },
                { "Stop Loading / Dismiss Bar", {"Esc"}, {}, "cancel escape find reader" },
                { "Home Page", {"Alt", "Home"}, {"Ctrl", "Shift", "H"}, "start page" },
                { "History", {"Ctrl", "H"}, {}, "visited pages recent" },
                { "Downloads", {"Ctrl", "J"}, {"Ctrl", "Shift", "Y"}, "files saved" },
            },
        },
        {
            "Tabs & Spaces",
            {
                { "New Tab", {"Ctrl", "T"}, {}, "open create" },
                { "Close Current Tab", {"Ctrl", "W"}, {"Ctrl", "F4"}, "remove" },
                { "Reopen Last Closed Tab", {"Ctrl", "Shift", "T"}, {}, "undo restore" },
                { "Duplicate Current Tab", {"Alt", "Shift", "D"}, {}, "clone copy" },
                { "Pin / Unpin Current Tab", {"Alt", "Shift", "P"}, {}, "favorite sticky" },
                { "Mute / Unmute Current Tab", {"Ctrl", "M"}, {}, "audio sound silence volume" },
                { "Next Tab (Tab Switcher)", {"Ctrl", "Tab"}, {}, "cycle mru recent" },
                { "Previous Tab (Tab Switcher)", {"Ctrl", "Shift", "Tab"}, {}, "cycle mru recent" },
                { "Next Tab (Tab Bar Order)", {"Ctrl", "PgDn"}, {}, "switch right" },
                { "Previous Tab (Tab Bar Order)", {"Ctrl", "PgUp"}, {}, "switch left" },
                { "Jump to Tab 1–8 / Last Tab", {"Ctrl", "1–9"}, {"Alt", "1–9"}, "number select index" },
                { "Tab Overview", {"Ctrl", "Shift", "Space"}, {"Alt", "Shift", "T"}, "grid expose all tabs" },
                { "Previous Space / Tab Group", {"Ctrl", "Alt", "↑"}, {"Ctrl", "Alt", "PgUp"}, "workspace window group" },
                { "Next Space / Tab Group", {"Ctrl", "Alt", "↓"}, {"Ctrl", "Alt", "PgDn"}, "workspace window group" },
                { "New Window", {"Ctrl", "N"}, {}, "create" },
                { "New Private Window", {"Ctrl", "Shift", "N"}, {"Ctrl", "Shift", "P"}, "incognito secret" },
                { "Close Window", {"Ctrl", "Shift", "W"}, {}, "quit exit" },
            },
        },
        {
            "Address & Command Bar",
            {
                { "Focus Address Bar", {"Ctrl", "L"}, {"Alt", "D"}, "url omnibox location search" },
                { "Command Bar", {"Ctrl", "K"}, {}, "spotlight palette quick actions search url" },
                { "Search Open Tabs", {"Ctrl", "Shift", "A"}, {}, "command bar find switch tab" },
                { "Copy Page URL", {"Ctrl", "Shift", "C"}, {}, "link clipboard share" },
                { "Copy URL as Markdown", {"Ctrl", "Alt", "Shift", "C"}, {}, "link clipboard md" },
                { "Bookmark Current Page", {"Ctrl", "D"}, {}, "favorite save star" },
                { "Bookmark All Tabs", {"Ctrl", "Shift", "D"}, {}, "save session folder" },
                { "Open Local File", {"Ctrl", "O"}, {}, "html pdf file chooser" },
            },
        },
        {
            "Find & Page",
            {
                { "Find in Page", {"Ctrl", "F"}, {}, "search text" },
                { "Find Next Match", {"Ctrl", "G"}, {"F3"}, "search forward" },
                { "Find Previous Match", {"Ctrl", "Shift", "G"}, {"Shift", "F3"}, "search backward" },
                { "Use Selection for Find", {"Ctrl", "E"}, {}, "search selected" },
                { "Zoom In", {"Ctrl", "+"}, {}, "scale larger bigger text" },
                { "Zoom Out", {"Ctrl", "-"}, {}, "scale smaller text" },
                { "Reset Zoom", {"Ctrl", "0"}, {}, "actual size 100%" },
                { "Toggle Reader Mode", {"F9"}, {"Alt", "Shift", "R"}, "article clean reading" },
                { "Picture-in-Picture Video", {"Alt", "Shift", "V"}, {}, "pip float media" },
                { "Toggle Full Screen", {"F11"}, {}, "maximize borderless" },
                { "Save Page", {"Ctrl", "S"}, {}, "export mhtml html" },
                { "Print Page", {"Ctrl", "P"}, {}, "pdf paper" },
            },
        },
        {
            "Sidebar & Tools",
            {
                { "Toggle Sidebar", {"Ctrl", "Shift", "L"}, {"Ctrl", "Alt", "S"}, "panel vertical tabs" },
                { "Spaces Sidebar", {"Ctrl", "Alt", "1"}, {}, "windows groups" },
                { "Vertical Tabs Sidebar", {"Ctrl", "Alt", "2"}, {}, "tab tree" },
                { "Bookmarks Sidebar", {"Ctrl", "Alt", "3"}, {}, "favorites" },
                { "Reading List Sidebar", {"Ctrl", "Alt", "4"}, {}, "saved articles" },
                { "Toggle Bookmarks Bar", {"Ctrl", "Shift", "B"}, {}, "favorites toolbar" },
                { "Bookmarks Manager", {"Ctrl", "Shift", "O"}, {}, "organize library" },
                { "Toggle Focus Mode", {"Ctrl", "Alt", "F"}, {}, "minimal distraction free zen" },
                { "Task Manager", {"Shift", "Esc"}, {}, "processes memory cpu tabs" },
                { "Web Inspector / DevTools", {"F12"}, {"Ctrl", "Shift", "I"}, "developer console debug" },
                { "View Page Source", {"Ctrl", "U"}, {}, "html code" },
                { "Settings", {"Ctrl", ","}, {}, "preferences options" },
                { "Website Settings", {"Ctrl", "Alt", ","}, {}, "site permissions" },
                { "Keyboard Shortcuts", {"Ctrl", "?"}, {}, "help cheat sheet hotkeys" },
            },
        },
        {
            "Accessibility",
            {
                { "Cycle Focus Forward", {"F6"}, {}, "region toolbar bookmarks page sidebar" },
                { "Cycle Focus Backward", {"Shift", "F6"}, {}, "region reverse toolbar bookmarks page sidebar" },
                { "Toggle Caret Browsing", {"F7"}, {}, "cursor text navigation keyboard selection" },
                { "Quit Browser", {"Ctrl", "Q"}, {}, "exit close all" },
            },
        },
    };
    return sections;
}

GtkWidget*
make_keycap_group(const std::vector<const char*>& keys)
{
    GtkWidget* group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_valign(group, GTK_ALIGN_CENTER);
    for (const char* key : keys) {
        GtkWidget* cap = gtk_label_new(key);
        gtk_widget_add_css_class(cap, "cirrus-keycap");
        gtk_widget_set_valign(cap, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(group), cap);
    }
    return group;
}

GtkWidget*
make_shortcut_row(const ShortcutSpec& spec)
{
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(row, "cirrus-shortcuts-row");
    gtk_widget_set_hexpand(row, TRUE);
    gtk_widget_set_margin_start(row, 14);
    gtk_widget_set_margin_end(row, 14);
    gtk_widget_set_margin_top(row, 8);
    gtk_widget_set_margin_bottom(row, 8);

    GtkWidget* label = gtk_label_new(_(spec.label));
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row), label);

    GtkWidget* keys_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(keys_box, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(keys_box), make_keycap_group(spec.primary_keys));

    if (!spec.alt_keys.empty()) {
        GtkWidget* sep = gtk_label_new(_("or"));
        gtk_widget_add_css_class(sep, "dim-label");
        gtk_widget_add_css_class(sep, "caption");
        gtk_widget_set_valign(sep, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(keys_box), sep);
        gtk_box_append(GTK_BOX(keys_box), make_keycap_group(spec.alt_keys));
    }

    gtk_box_append(GTK_BOX(row), keys_box);
    return row;
}

} // namespace

struct _CirrusShortcutsDialog {
    AdwDialog parent_instance;

    GWeakRef parent_window_weak;
    GtkWidget* chrome_card;
    GtkSearchEntry* search_entry;
    GtkWidget* sections_box;
    GtkWidget* empty_state_label;
    guint focus_idle_id;
    ShortcutsDialogCppData* cpp_data;
};

G_DEFINE_TYPE(CirrusShortcutsDialog, cirrus_shortcuts_dialog, ADW_TYPE_DIALOG)

static void
apply_filter(CirrusShortcutsDialog* self)
{
    if (!self || !self->cpp_data || !self->search_entry) {
        return;
    }

    const char* raw_text = gtk_editable_get_text(GTK_EDITABLE(self->search_entry));
    const std::vector<std::string> tokens = split_tokens(raw_text ? raw_text : "");

    int visible_sections = 0;
    for (const SectionEntry& section : self->cpp_data->sections) {
        bool any_row_visible = false;
        for (const RowEntry& row : section.rows) {
            bool matches = true;
            for (const std::string& token : tokens) {
                if (row.search_haystack.find(token) == std::string::npos) {
                    matches = false;
                    break;
                }
            }
            gtk_widget_set_visible(row.row_widget, matches ? TRUE : FALSE);
            if (row.separator_above) {
                gtk_widget_set_visible(row.separator_above, (matches && any_row_visible) ? TRUE : FALSE);
            }
            if (matches) {
                any_row_visible = true;
            }
        }
        gtk_widget_set_visible(section.section_container, any_row_visible ? TRUE : FALSE);
        if (any_row_visible) {
            ++visible_sections;
        }
    }

    if (self->empty_state_label) {
        gtk_widget_set_visible(self->empty_state_label, visible_sections == 0 ? TRUE : FALSE);
    }
}

static void
on_search_changed(GtkSearchEntry* entry, gpointer user_data)
{
    (void)entry;
    apply_filter(CIRRUS_SHORTCUTS_DIALOG(user_data));
}

static gboolean
handle_escape_action(CirrusShortcutsDialog* self)
{
    if (!self) {
        return FALSE;
    }
    if (self->search_entry) {
        const char* text = gtk_editable_get_text(GTK_EDITABLE(self->search_entry));
        if (text && *text != '\0') {
            gtk_editable_set_text(GTK_EDITABLE(self->search_entry), "");
            gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
            return TRUE;
        }
    }
    adw_dialog_close(ADW_DIALOG(self));
    return TRUE;
}

static void
on_search_stop(GtkSearchEntry* entry, gpointer user_data)
{
    (void)entry;
    handle_escape_action(CIRRUS_SHORTCUTS_DIALOG(user_data));
}

static bool
is_widget_or_descendant_focused(GtkWidget* widget)
{
    if (!widget) {
        return false;
    }
    if (gtk_widget_has_focus(widget)) {
        return true;
    }
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!root) {
        return false;
    }
    GtkWidget* focused = gtk_root_get_focus(root);
    return focused && (focused == widget || gtk_widget_is_ancestor(focused, widget));
}

static gboolean
on_dialog_key_pressed(
    GtkEventControllerKey* controller,
    guint keyval,
    guint keycode,
    GdkModifierType state,
    gpointer user_data)
{
    (void)controller;
    (void)keycode;
    auto* self = CIRRUS_SHORTCUTS_DIALOG(user_data);
    if (keyval == GDK_KEY_Escape) {
        return handle_escape_action(self);
    }

    if (!self->search_entry) {
        return FALSE;
    }

    const GdkModifierType mods = static_cast<GdkModifierType>(
        state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK));

    // Ctrl+F focuses and selects the search entry
    if ((state & GDK_CONTROL_MASK) && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
        gtk_editable_select_region(GTK_EDITABLE(self->search_entry), 0, -1);
        return TRUE;
    }

    if (mods == 0 && !is_widget_or_descendant_focused(GTK_WIDGET(self->search_entry))) {
        if (keyval == GDK_KEY_BackSpace) {
            const char* cur = gtk_editable_get_text(GTK_EDITABLE(self->search_entry));
            std::string s = cur ? cur : "";
            if (!s.empty()) {
                const char* last = g_utf8_prev_char(s.c_str() + s.size());
                s.resize(static_cast<size_t>(last - s.c_str()));
                gtk_editable_set_text(GTK_EDITABLE(self->search_entry), s.c_str());
            }
            gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
            gtk_editable_set_position(GTK_EDITABLE(self->search_entry), -1);
            return TRUE;
        }

        const gunichar ch = gdk_keyval_to_unicode(keyval);
        if (ch != 0 && g_unichar_isprint(ch) && keyval != GDK_KEY_space) {
            char utf8[8]{};
            const int len = g_unichar_to_utf8(ch, utf8);
            if (len > 0) {
                const char* cur = gtk_editable_get_text(GTK_EDITABLE(self->search_entry));
                std::string s = cur ? cur : "";
                s.append(utf8, static_cast<size_t>(len));
                gtk_editable_set_text(GTK_EDITABLE(self->search_entry), s.c_str());
                gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
                gtk_editable_set_position(GTK_EDITABLE(self->search_entry), -1);
                return TRUE;
            }
        }
    }

    return FALSE;
}

static gboolean
focus_search_idle_cb(gpointer user_data)
{
    auto* self = CIRRUS_SHORTCUTS_DIALOG(user_data);
    self->focus_idle_id = 0;
    if (self->search_entry && gtk_widget_get_mapped(GTK_WIDGET(self->search_entry))) {
        gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
    }
    return G_SOURCE_REMOVE;
}

static void
on_dialog_map(GtkWidget* widget, gpointer user_data)
{
    (void)user_data;
    auto* self = CIRRUS_SHORTCUTS_DIALOG(widget);
    if (self->search_entry) {
        gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
        if (self->focus_idle_id == 0) {
            self->focus_idle_id = g_idle_add(focus_search_idle_cb, self);
        }
    }
}

static void
on_dialog_unmap(GtkWidget* widget, gpointer user_data)
{
    (void)user_data;
    auto* self = CIRRUS_SHORTCUTS_DIALOG(widget);
    if (self->focus_idle_id != 0) {
        g_source_remove(self->focus_idle_id);
        self->focus_idle_id = 0;
    }
}

static void
restore_parent_webpage_focus(CirrusShortcutsDialog* self)
{
    GObject* parent_obj = static_cast<GObject*>(g_weak_ref_get(&self->parent_window_weak));
    if (!parent_obj) {
        return;
    }
    if (MAIN_IS_WINDOW(parent_obj)) {
        MainWindow* win = MAIN_WINDOW(parent_obj);
        OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
        if (content) {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
            if (WebKitWebView* web_view = orion_webview_tab_content_get_displayed_webview(content)) {
                gtk_widget_grab_focus(GTK_WIDGET(web_view));
                g_object_unref(parent_obj);
                return;
            }
#endif
            gtk_widget_grab_focus(GTK_WIDGET(content));
        }
    }
    g_object_unref(parent_obj);
}

static void
on_dialog_closed(AdwDialog* dialog, gpointer user_data)
{
    (void)user_data;
    auto* self = CIRRUS_SHORTCUTS_DIALOG(dialog);
    if (self->focus_idle_id != 0) {
        g_source_remove(self->focus_idle_id);
        self->focus_idle_id = 0;
    }
    restore_parent_webpage_focus(self);
}

static void
cirrus_shortcuts_dialog_dispose(GObject* object)
{
    auto* self = CIRRUS_SHORTCUTS_DIALOG(object);
    if (self->focus_idle_id != 0) {
        g_source_remove(self->focus_idle_id);
        self->focus_idle_id = 0;
    }
    g_weak_ref_clear(&self->parent_window_weak);
    if (self->cpp_data) {
        delete self->cpp_data;
        self->cpp_data = nullptr;
    }
    G_OBJECT_CLASS(cirrus_shortcuts_dialog_parent_class)->dispose(object);
}

static void
cirrus_shortcuts_dialog_class_init(CirrusShortcutsDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = cirrus_shortcuts_dialog_dispose;
}

static void
cirrus_shortcuts_dialog_init(CirrusShortcutsDialog* self)
{
    g_weak_ref_init(&self->parent_window_weak, nullptr);
    self->chrome_card = nullptr;
    self->search_entry = nullptr;
    self->sections_box = nullptr;
    self->empty_state_label = nullptr;
    self->focus_idle_id = 0;
    self->cpp_data = new ShortcutsDialogCppData();

    gtk_widget_add_css_class(GTK_WIDGET(self), "cirrus-sheet-host");
    gtk_widget_add_css_class(GTK_WIDGET(self), "cirrus-shortcuts-dialog");
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(body, "cirrus-shortcuts-dialog");
    gtk_widget_set_margin_start(body, 16);
    gtk_widget_set_margin_end(body, 16);
    gtk_widget_set_margin_top(body, 10);
    gtk_widget_set_margin_bottom(body, 16);

    GtkWidget* search = gtk_search_entry_new();
    gtk_widget_add_css_class(search, "cirrus-shortcuts-search");
    gtk_widget_set_hexpand(search, TRUE);
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), _("Search shortcuts…"));
    gtk_search_entry_set_search_delay(GTK_SEARCH_ENTRY(search), 0);
    g_signal_connect(search, "search-changed", G_CALLBACK(on_search_changed), self);
    g_signal_connect(search, "stop-search", G_CALLBACK(on_search_stop), self);
    self->search_entry = GTK_SEARCH_ENTRY(search);
    gtk_box_append(GTK_BOX(body), search);

    GtkWidget* scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scrolled), 320);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 520);
    gtk_widget_set_hexpand(scrolled, TRUE);

    GtkWidget* content_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_hexpand(content_box, TRUE);
    gtk_widget_set_margin_top(content_box, 2);
    gtk_widget_set_margin_bottom(content_box, 4);
    self->sections_box = content_box;

    for (const SectionSpec& section : get_shortcut_sections()) {
        GtkWidget* section_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_hexpand(section_box, TRUE);

        GtkWidget* title_label = gtk_label_new(_(section.title));
        gtk_label_set_xalign(GTK_LABEL(title_label), 0.0f);
        gtk_widget_add_css_class(title_label, "cirrus-shortcuts-section-title");
        gtk_widget_set_margin_start(title_label, 4);
        gtk_box_append(GTK_BOX(section_box), title_label);

        GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
        cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 2, 0, 2, 0);
        gtk_widget_set_hexpand(card, TRUE);

        GtkWidget* rows_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_hexpand(rows_box, TRUE);

        SectionEntry entry{};
        entry.section_container = section_box;
        entry.rows.reserve(section.items.size());

        bool first_row = true;
        for (const ShortcutSpec& item : section.items) {
            GtkWidget* sep = nullptr;
            if (!first_row) {
                sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
                gtk_widget_set_margin_start(sep, 14);
                gtk_widget_set_margin_end(sep, 14);
                gtk_box_append(GTK_BOX(rows_box), sep);
            }
            first_row = false;

            GtkWidget* row = make_shortcut_row(item);
            gtk_box_append(GTK_BOX(rows_box), row);

            entry.rows.push_back(RowEntry{
                .row_widget = row,
                .separator_above = sep,
                .search_haystack = build_search_haystack(section.title, item),
            });
        }

        cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), rows_box);
        gtk_box_append(GTK_BOX(section_box), card);
        gtk_box_append(GTK_BOX(content_box), section_box);

        self->cpp_data->sections.push_back(std::move(entry));
    }

    GtkWidget* empty_label = gtk_label_new(_("No matching shortcuts"));
    gtk_widget_add_css_class(empty_label, "dim-label");
    gtk_widget_set_margin_top(empty_label, 36);
    gtk_widget_set_margin_bottom(empty_label, 36);
    gtk_widget_set_halign(empty_label, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(empty_label, FALSE);
    self->empty_state_label = empty_label;
    gtk_box_append(GTK_BOX(content_box), empty_label);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), content_box);
    gtk_box_append(GTK_BOX(body), scrolled);

    self->chrome_card = cirrus_sheet_chrome_new(_("Keyboard Shortcuts"), body, 620, ADW_DIALOG(self));
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
    adw_dialog_set_focus(ADW_DIALOG(self), GTK_WIDGET(self->search_entry));

    GtkEventController* key_controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_controller, GTK_PHASE_CAPTURE);
    g_signal_connect(key_controller, "key-pressed", G_CALLBACK(on_dialog_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_controller);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
    g_signal_connect(self, "unmap", G_CALLBACK(on_dialog_unmap), nullptr);
    g_signal_connect(self, "closed", G_CALLBACK(on_dialog_closed), nullptr);
}

AdwDialog*
shortcuts_dialog_new(void)
{
    return ADW_DIALOG(g_object_new(CIRRUS_TYPE_SHORTCUTS_DIALOG, nullptr));
}

void
shortcuts_dialog_present(GtkWidget* parent)
{
    if (!parent) {
        return;
    }

    auto* ref = static_cast<ParentDialogRef*>(
        g_object_get_data(G_OBJECT(parent), "cirrus-shortcuts-dialog-ref"));
    if (ref) {
        if (GObject* existing = static_cast<GObject*>(g_weak_ref_get(&ref->weak))) {
            adw_dialog_close(ADW_DIALOG(existing));
            g_object_unref(existing);
            return;
        }
    } else {
        ref = new ParentDialogRef();
        g_object_set_data_full(
            G_OBJECT(parent),
            "cirrus-shortcuts-dialog-ref",
            ref,
            [](gpointer data) { delete static_cast<ParentDialogRef*>(data); });
    }

    AdwDialog* dialog = shortcuts_dialog_new();
    auto* self = CIRRUS_SHORTCUTS_DIALOG(dialog);
    g_weak_ref_set(&self->parent_window_weak, parent);
    g_weak_ref_set(&ref->weak, dialog);

    adw_dialog_present(dialog, parent);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}
