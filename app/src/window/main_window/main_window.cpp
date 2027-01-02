#define ENABLE_VERBOSE_LOGS 0
#define ENABLE_ITP_SUMMARY 0
#define ENABLE_KAGI_SERVICE 1

#include <gtk/gtk.h>
#include <gdk/gdk.h>
#include <adwaita.h>

#include <rfl/json.hpp>

#include <vector>
#include <list>
#include <string>
#include <iostream>
#include <functional>
#include <sstream>
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <format>
#include <chrono>

#include <common/src/log.h>
#include <common/src/uri.h>
#include <common/src/error.h>
#include <core/settings.h>
#include <common/src/defer.h>
#include <common/src/uuid.h>
#include <common/src/string_util.h>
#include <common/src/filter_list.h>
#include <core/webextensions/runtime.h>

#include "main_window.h"
#include "liquid_glass_view.h"
#include "trackpad_gestures.h"
#include "app.h"
#include "orion_window_iface.h"
#include "action/main_window/action.h"
#include "action/main_window/action_map.h"
#include "window/settings_for_website_dialog.h"
#include "window/privacy_popover.h"
#include "window/rss_feeds_popover.h"
#include "window/page_tweaks_popover.h"
#include "window/save_window_popover.h"
#include "window/search_popover.h"
#include "window/search_completion_popover.h"
#include "window/add_bookmark_dialog.h"
#include "window/bookmarks_dialog.h"
#include "window/downloads_dialog.h"
#include "window/window_list_popover.h"
#include "window/certificate_info_dialog.h"
#include "window/main_window/header/header_bar.h"
#include "window/main_window/header/bookmarks_bar.h"
#include "window/main_window/sidebar/reading_list_toggle_group.h"
#include "window/main_window/sidebar/sidebar.h"
#include "window/main_window/sidebar/sidebar_current_window_tabs_view.h"
#include "cirruskit/cirrus_kit.h"
#include "cirruskit/menu_hover_controller.h"
#include "window/main_window/js_sidebar/js_sidebar.h"
#include "window/search_recommendations.h"
#include "window/window_list_box.h"
#include "window/profiles_icon_selection_box.h"
#include "window/main_window/menu/profile_windows_submenu.h"
#include "window/main_window/menu/new_tab_menu.h"

#include "util/click_util.h"
#include "util/dialog_util.h"
#include "util/text_util.h"
#include "util/toolbar_util.h"
#include "util/bookmarks_util.h"
#include "util/tab_context_menu.h"
#include "util/url_or_search_detector.h"
#include "util/file_util.h"
#include "util/ptr_util.h"
#include "util/css_util.h"
#include "util/action_util.h"
#include "util/menu_util.h"
#include "util/profile_manager.h"
#include "util/enum_util.h"
#include "util/settings_util.h"
#include "util/power_efficiency.h"

#include "window/accelerator_widget/orion_accelerator_entry.h"
#include "window/editable_cell_widget/orion_editable_cell_entry.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"
#include "window/orion_webview_tabview_widgets/orion_address_entry.h"
#include "window/programmable_button_popover.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/main_menu/main_menu.h"
#include "window/main_window/menu/profiles_button_menu.h"
#include "window/scaled_container/scaled_container.h"
#include "window/main_window/header/tab_bar.h"
#include "window/tab_switcher.h"
#include "cirruskit/cirrus_controls.h"
#include "window/set_default_search_engine_dialog.h"
#include "content_block/embedded_filter_lists.h"
#include "util/design_util.h"
#include "util/favorites_util.h"
#include <core/default_favorites.h>

//#define ENABLE_WEBKIT 1 //TODO: temporary hack to enable code autocompletion, remove 

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

namespace //force internal linkage to avoid potential ODR violations
{
    struct MainWindowCppWrapper
    {
        orion::ProfileId profile_id; // current profile ID of this main window
        orion::WindowId window_id;
        orion::ObserverId profiles_change_observer;
        orion::ObserverId programmable_buttons_observer;
        orion::ObserverId tab_layout_setting_observer;
        orion::ObserverId bookmarks_bar_visibility_observer;
        orion::ObserverId focus_mode_observer;
        orion::ObserverId bookmarks_bar_style_observer;
        orion::ObserverId toolbar_item_style_observer;
        orion::ObserverId window_list_button_style_observer;
        orion::ObserverId profiles_button_style_observer;
        orion::ObserverId show_tab_preview_on_hover_observer;
        orion::ObserverId recently_bookmarked_change_observer;
        orion::ObserverId all_bookmarked_change_observer;
        orion::ObserverId all_folders_change_observer;
        orion::ObserverId show_recently_opened_on_top_observer;
        orion::ObserverId switch_saved_windows_in_place_observer;
        orion::ObserverId use_tab_switcher_ui_for_ctrl_tab_observer;
        orion::ObserverId tab_switch_order_observer;
        orion::ObserverId windows_change_observer;
        orion::ObserverId bookmarks_change_observer;
        orion::ObserverId recently_closed_tabs_observer;
        orion::ObserverId show_favicons_inside_tabs_observer;
        orion::ObserverId always_show_website_titles_in_tabs_observer;
        orion::ObserverId open_new_tab_next_to_current_tab_observer;
        orion::ObserverId file_download_location_observer;
        orion::ObserverId file_download_custom_path_observer;
        orion::ObserverId show_sidebar_observer;
        orion::ObserverId auto_show_sidebar_observer;
        orion::ObserverId auto_show_sidebar_in_fullscreen_observer;
        orion::ObserverId sidebar_material_observer;
        orion::ObserverId always_show_toolbar_in_fullscreen_observer;
        orion::ObserverId show_status_bar_on_link_hover_observer;
        orion::ObserverId web_views_observer;
        orion::ObserverId when_opening_link_in_new_tab_make_it_active_observer;
        orion::ObserverId reader_mode_font_size_index_observer;
        orion::ObserverId reader_mode_background_type_observer;
        orion::ObserverId reader_mode_font_name_observer;
        orion::ObserverId reader_mode_document_width_observer;
        orion::ObserverId reader_mode_text_alignment_observer;
        orion::ObserverId reader_mode_border_shadow_enabled_observer;
        orion::ObserverId low_power_mode_setting_observer;
        orion::ObserverId page_tweaks_observer;

        ContextMenuData context_menu_data;
        
        std::shared_ptr<orion::bridge::ProfileWorld> profile_world;
        std::shared_ptr<orion::KagiService> kagi_service;

        // We cannot embed std::map directly (or indirectly using this wrapper struct) into MainWindow
        // (which inherits from AdwApplicationWindow) because it would trigger "‘offsetof’ within
        // non-standard-layout type" compile warning (= error), so we use a pointer to std::map instead.
        // The map holds strong references to the tab views. In the future, this map can be refactored
        // to class container that will have better encapsulation and be less error-prone.
        std::map<orion::WindowId, OrionWebviewTabView*>* tab_view_map;
        std::map<orion::ProgrammableButtonId, orion::gtk::StrongRefWrapper>* programmable_button_shortcut_map;

        std::string current_website;

        std::unique_ptr<MainWindowNewFromBackendCb> done_cb;
        std::unique_ptr<orion::gtk::TrackpadGestures> trackpad_gestures;

        // Per-window isolated Spaces owned by this MainWindow (ordered).
        std::vector<orion::WindowId> space_ids;
        bool owner_space_promoted = false;
    };
}

namespace {

static std::string
window_spaces_ini_path()
{
    char* path = g_build_filename(g_get_user_data_dir(), "cirrus", "window_spaces.ini", nullptr);
    std::string out = path ? path : "";
    g_free(path);
    return out;
}

static std::string
window_spaces_key(orion::ProfileId profile_id, orion::WindowId owner_id)
{
    return std::to_string(profile_id.value) + ":" + std::to_string(owner_id.value);
}

static std::vector<orion::WindowId>
window_spaces_load(orion::ProfileId profile_id, orion::WindowId owner_id)
{
    std::vector<orion::WindowId> ids;
    if (owner_id.value != 0) {
        ids.push_back(owner_id);
    }
    const std::string path = window_spaces_ini_path();
    if (path.empty()) return ids;

    GKeyFile* kf = g_key_file_new();
    defer([kf] { g_key_file_unref(kf); });
    if (!g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE, nullptr)) {
        return ids;
    }

    const std::string key = window_spaces_key(profile_id, owner_id);
    char* raw = g_key_file_get_string(kf, "spaces", key.c_str(), nullptr);
    if (!raw) return ids;
    defer([raw] { g_free(raw); });

    std::vector<orion::WindowId> parsed;
    const char* p = raw;
    while (*p != '\0') {
        char* end = nullptr;
        gint64 v = g_ascii_strtoll(p, &end, 10);
        if (end && end != p && v > 0) {
            orion::WindowId wid(v);
            if (std::find(parsed.begin(), parsed.end(), wid) == parsed.end()) {
                parsed.push_back(wid);
            }
            p = end;
        } else {
            ++p;
        }
        while (*p == ',' || *p == ' ' || *p == '\t') ++p;
    }

    if (parsed.empty()) return ids;
    if (owner_id.value != 0 &&
        std::find(parsed.begin(), parsed.end(), owner_id) == parsed.end()) {
        parsed.insert(parsed.begin(), owner_id);
    }
    return parsed;
}

static void
window_spaces_save(
    orion::ProfileId profile_id,
    orion::WindowId owner_id,
    const std::vector<orion::WindowId>& space_ids)
{
    if (owner_id.value == 0) return;
    const std::string path = window_spaces_ini_path();
    if (path.empty()) return;

    GKeyFile* kf = g_key_file_new();
    defer([kf] { g_key_file_unref(kf); });
    g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE, nullptr);

    const std::string key = window_spaces_key(profile_id, owner_id);
    if (space_ids.size() <= 1) {
        g_key_file_remove_key(kf, "spaces", key.c_str(), nullptr);
    } else {
        std::string val;
        for (size_t i = 0; i < space_ids.size(); ++i) {
            if (i > 0) val.push_back(',');
            val += std::to_string(space_ids[i].value);
        }
        g_key_file_set_string(kf, "spaces", key.c_str(), val.c_str());
    }

    char* dir = g_path_get_dirname(path.c_str());
    if (dir) {
        g_mkdir_with_parents(dir, 0700);
        g_free(dir);
    }
    gsize len = 0;
    char* data = g_key_file_to_data(kf, &len, nullptr);
    if (data) {
        g_file_set_contents(path.c_str(), data, static_cast<gssize>(len), nullptr);
        g_free(data);
    }
}

static void
window_spaces_erase(orion::ProfileId profile_id, orion::WindowId owner_id)
{
    if (owner_id.value == 0) return;
    const std::string path = window_spaces_ini_path();
    if (path.empty()) return;

    GKeyFile* kf = g_key_file_new();
    defer([kf] { g_key_file_unref(kf); });
    if (!g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE, nullptr)) {
        return;
    }

    const std::string key = window_spaces_key(profile_id, owner_id);
    if (!g_key_file_remove_key(kf, "spaces", key.c_str(), nullptr)) {
        return;
    }

    gsize len = 0;
    char* data = g_key_file_to_data(kf, &len, nullptr);
    if (data) {
        g_file_set_contents(path.c_str(), data, static_cast<gssize>(len), nullptr);
        g_free(data);
    }
}

} // namespace

struct _MainWindow
{
	AdwApplicationWindow parent;

    HeaderBar* header_bar;
    EraseElementsBar* erase_elements_bar;
    BookmarksBar* bookmarks_bar;
    FindBar* find_bar;
    AdwOverlaySplitView* overlay_split_view;
    OrionWallpaperGlass* sidebar_glass;
    Sidebar* sidebar;
    GtkWidget* sidebar_resize_handle;
    double sidebar_width;
    double sidebar_drag_start_width;
    double sidebar_drag_start_root_x;
    double sidebar_drag_start_local_x;
    guint pending_sidebar_visibility_tick_id;
    gboolean pending_sidebar_visible;
    gboolean initial_sidebar_sync_done;
    gboolean initial_show_sidebar_loaded;
    gboolean initial_tab_layout_loaded;
    guint initial_sidebar_sync_idle_id;
    AdwOverlaySplitView* js_sidebar_split_view;


	// Context menus (presented typically after a right-click)
	GtkPopoverMenu* sidebar_button_popover;
	GtkPopoverMenu* window_list_button_popover;
	GtkPopoverMenu* profiles_button_popover;
    GtkPopoverMenu* tabbar_tab_popover; // reused for each tab in the tab bar
    GtkPopover* programmable_button_popover;
    GMenuModel* main_menu_model;
    GMenu* profiles_list_menu;
    GMenu* current_profile_menu;
    GMenu* profile_windows_submenu;
    GMenu* recently_bookmarked_menu;
    GMenu* all_bookmarks_section;
    gboolean profiles_button_popover_is_open;
	GtkPopoverMenu* address_focus_mode_button_popover;
	GtkPopoverMenu* reader_mode_button_popover;
	GtkPopoverMenu* rss_feeds_button_popover;
	GtkPopoverMenu* certificates_button_popover;
	GtkPopoverMenu* address_entry_popover;
	GtkPopoverMenu* reload_page_button_popover;
	GtkPopoverMenu* share_button_popover; // on left-click

	GtkBox* page_content_box;
	GtkPopoverMenu* page_content_box_popover;
    GtkPopoverMenu* toolbar_box_popover;

	GtkPopover* privacy_popover;
	GtkPopover* rss_feeds_popover;
	GtkPopover* page_tweaks_popover;
	GtkPopover* save_window_popover;
	GtkPopover* reader_mode_unavailable_popover;
	GtkPopover* downloads_popover;
	GtkPopover* window_list_popover;

    TabSwitcher* tab_switcher;
    CommandBar* command_bar;

	GtkScrolledWindow* page_content_window;
	AdwTabPage* page_content_tabpage;
	OrionWebviewTabView* page_content_tabview;
    AdwTabOverview* tab_overview;
    gboolean tab_overview_closing;
    guint tab_overview_close_timer_id;
    guint tab_overview_open_settle_timer_id;
    guint tab_overview_stagger_timer_id;
    gulong tab_overview_layer_unmap_handler_id;
    GtkWidget* tab_overview_layer_watched;

    GtkWidget* last_right_clicked_widget;
    const char* profile_name;

    //Borderless state can be obtained from window.
    gboolean webkit_fullscreen = FALSE; // JavaScript-induced fullscreen
    gboolean window_borderless; // tracks desired UI Fullscreen state of the window (ignores webkit fullscreen)
    gboolean ui_hidden = FALSE; // top bar hidden (focus mode, or auto-hide in fullscreen)
    gboolean focus_mode = FALSE;
    gboolean toolbar_revealed_for_address_focus = FALSE;
    gboolean is_displaying_link_overlay = FALSE; // status bar

    GtkRevealer* main_ui_revealer;
    GtkRevealer* link_overlay_revealer;
    GtkOverlay* page_content_overlay;
    GtkWidget* swipe_back_pill;
    GtkWidget* swipe_forward_pill;
    GtkWidget* pull_refresh_pill;
    GtkRevealer* zoom_hud_revealer;
    GtkLabel* zoom_hud_label;

    GdkTexture* card_blur_cache;
    uint64_t card_blur_fingerprint;
    float card_blur_w;
    float card_blur_h;
    gboolean card_blur_dark;
    OrionLiquidGlassView* main_toolbar_view;

    GtkLabel* link_label;

    MainWindowCppWrapper wrapper;
    gboolean is_active = FALSE; // whether this window has focus
    gboolean initial_address_focus_pending = TRUE;
    gboolean initial_tabs_loaded = FALSE;
    gboolean initial_toolbar_ready = FALSE;
    gboolean pending_focus_webview_on_activate = FALSE;
    guint initial_address_focus_timer_id = 0;
    GtkBox* page_tabview_box;
    GtkBox* main_box;
    GtkBox* tab_bar_box;
    TabBar* tab_bar;

    gboolean settings_dialog_open = FALSE; // whether Settings dialog is currently presented

    GtkDropTarget* drop_target;
    GtkShortcutController* programmable_button_shortcut_controller;

    guint dnd_hover_timeout_handler;

    GBinding* tab_view_title_binding;
    GBinding* page_title_binding; // tab view title -> header bar page title (sidebar layout)
    gboolean sidebar_layout;      // tab_layout is vertical: the 0.6 sidebar layout is applied
    gboolean show_bookmarks_bar_setting; // persisted show_bookmarks_bar choice (hidden in sidebar_layout)
    GtkRevealer* header_bar_revealer;
    GtkOverlay* top_bar_overlay;
    orion::PrivateMode private_mode; //will be set to 0 (== orion::PrivateMode::no) upon gobject creation, glib does not respect default initialisation specified here

    double mouse_x;
    double mouse_y;

    GtkExpressionWatch* reader_mode_enabled_watch;

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitUserScript* reader_template_script;
#endif
    ProfileDataHolder* profile_data_holder;
};

static void
main_window_orion_window_iface_init(OrionWindowInterface* iface) {} //noop, iface provides only properties which are overriden in class_init

G_DEFINE_TYPE_WITH_CODE(MainWindow, main_window, ADW_TYPE_APPLICATION_WINDOW,
    G_IMPLEMENT_INTERFACE(ORION_TYPE_WINDOW, main_window_orion_window_iface_init))

// This is needed for custom properties of main window
enum {
    PROP_0,
    PROP_TAB_VIEW,
    PROP_NEW_FROM_BACKEND_CB,
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    PROP_READER_TEMPLATE_SCRIPT,
#endif

    //property overrides
    PROP_WINDOW_ID,
    PROP_PROFILE_ID,
    PROP_PROFILE_DATA_HOLDER,
    PROP_PRIVATE_MODE,
    PROP_WEB_VIEW_FACTORY,
    PROP_URI,
    PROP_TLS_STATUS,
    PROP_BACK_LIST,
    PROP_FORWARD_LIST,
    N_PROPS,
};

enum {
    SIG_PRIMARY_PRESSED,
    N_SIGNALS,
};

static GParamSpec* obj_properties[N_PROPS] = { NULL, };
static guint signals[N_SIGNALS] = {0};

namespace orion::gtk {

MainWindow*
get_root_main_window(GtkWidget* widget)
{
    if (!widget) return NULL;
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!MAIN_IS_WINDOW(root)) {
        return NULL;
    }
    return MAIN_WINDOW(root);
}

} // namespace orion::gtk

OrionWebviewTabContent*
main_window_get_current_tab_content(MainWindow* self)
{
    OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(self);
    if (!tab_view) {
        orion::log_warning("main_window_get_current_tab_content: failed to get current tab view");
        return NULL;
    }
    return orion_webview_tab_view_get_current_tab_content(tab_view);
}

static void
main_window_sync_page_zoom_button(MainWindow* self)
{
    main_window_sync_trackpad_gestures(self);
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (!content) return;
    orion_webview_tab_content_sync_webview_zoom_level(content);
}

static void
main_window_sync_popup_blocked_button(MainWindow* self)
{
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    guint count = content ? (guint)orion_webview_tab_content_get_blocked_popup_urls(content).size() : 0;
#else
    guint count = 0;
#endif
    main_window_update_popup_blocked_button(self, count);
}

static void
main_window_set_property(GObject* object, guint property_id, const GValue* value, GParamSpec* pspec)
{
    MainWindow* self = MAIN_WINDOW(object);

    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(self);

    switch (property_id)
    {
        case PROP_PROFILE_ID:
            self->wrapper.profile_id = orion::ProfileId(g_value_get_int64(value));
            self->profile_data_holder = orion_app_ref_profile_data_holder(self->wrapper.profile_id);
            gtk_widget_insert_action_group(GTK_WIDGET(self), "profile", G_ACTION_GROUP(self->profile_data_holder));
            g_object_notify_by_pspec(object, obj_properties[PROP_PROFILE_DATA_HOLDER]);
            
            global_core_api->get_profiles({self->wrapper.profile_id}, [wrapped_ref](orion::GetProfilesReply reply){
                VERIFY_LOG(reply.err);
                if(reply.profiles.size()==0)
                {
                    orion::log_error("invalid profile id for main window set, changing to default");
                    //TODO: finish this sanity check
                    global_core_api->get_default_profile_id([wrapped_ref](orion::GetDefaultProfileIdReply reply){
                        MainWindow* win = MAIN_WINDOW(wrapped_ref->get());
                        if(reply.err)
                        {
                            if(win)
                            {
                                gtk_window_close(GTK_WINDOW(win));
                                g_object_unref(win);
                            }
                            VERIFY_LOG(reply.err);
                        }
                        if(win)
                        {
                            GValue* val = g_new(GValue, 1);
                            *val = G_VALUE_INIT;
                            g_value_set_int64(val, reply.profile_id.value);
                            //sadly a recursive algorithm but if get default profile id fails, this will just exit
                            g_object_set_property(G_OBJECT(val), "", val);
                            g_free(val);
                            g_object_unref(win);
                        }
                    });
                }
            });

            break;
        case PROP_WINDOW_ID:
            {
                self->wrapper.window_id = orion::WindowId(g_value_get_int64(value));
                if (self->wrapper.space_ids.empty() && self->wrapper.window_id.value != 0) {
                    self->wrapper.space_ids.push_back(self->wrapper.window_id);
                }
                GWeakRef* main_window_weak = g_new(GWeakRef, 1);
                g_weak_ref_init(main_window_weak, self);
                g_idle_add_full(G_PRIORITY_DEFAULT, [](gpointer data){
                    GWeakRef* main_window_weak = static_cast<GWeakRef*>(data);
                    MainWindow* self = MAIN_WINDOW(g_weak_ref_get(main_window_weak));
                    if(!self)
                    {
                        return G_SOURCE_REMOVE;
                    }
                    defer([self]{ g_object_unref(self); });
                    orion::SetSelectedWindowIdQuery query{};
                    query.profile_id = self->wrapper.profile_id;
                    query.window_id = self->wrapper.window_id;
                    orion::log_verbose("main_window_set_property: set_selected_window_id(%lld)", self->wrapper.window_id.value);
                    orion::gtk::WeakRefWrapper self_weak(self);
                    global_core_api->set_selected_window_id(query, [self_weak](orion::Error err){
                        VERIFY_LOG(err);
                        auto self_strong = self_weak.lock();
                        if (!self_strong) return;
                        MainWindow* self = MAIN_WINDOW(self_strong.get());
                        main_window_refresh_bookmark_icon(self);
                        main_window_sync_page_zoom_button(self);
                        main_window_sync_popup_blocked_button(self);
                    });
                    main_window_set_current_tab_view_by_window_id(self, self->wrapper.window_id, true);
                    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_WINDOW_ID]);
                    return G_SOURCE_REMOVE;
                }, main_window_weak, [](gpointer object){
                    g_weak_ref_clear(static_cast<GWeakRef*>(object));
                    g_free(object);
                });
            }
            break;
        case PROP_NEW_FROM_BACKEND_CB:
            if(g_value_get_pointer(value))
            {
                self->wrapper.done_cb.reset(static_cast<MainWindowNewFromBackendCb*>(g_value_get_pointer(value)));
            }
            break;
        case PROP_PRIVATE_MODE:
            {
                self->private_mode = static_cast<orion::PrivateMode>(g_value_get_int64(value));
                g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_PRIVATE_MODE]);
            }
            break;
        case PROP_URI:
            {
                const char* c_str = g_value_get_string(value);
                OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
                orion::Uri uri = orion::Uri::parse_user_input(c_str?c_str:"");
                if(view) orion_webview_tab_view_load_uri(view, uri);
            }
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
            break;
    }
}

static void
main_window_get_property(GObject* object, guint property_id, GValue* value, GParamSpec* pspec)
{
    MainWindow* self = MAIN_WINDOW(object);

    switch (property_id)
    {
        case PROP_PROFILE_ID:
            g_value_set_int64(value, self->wrapper.profile_id.value);
            break;
        case PROP_WINDOW_ID:
            g_value_set_int64(value, self->wrapper.window_id.value);
            break;
        case PROP_PRIVATE_MODE:
            g_value_set_int64(value, static_cast<gint64>(self->private_mode));
            break;
        case PROP_TAB_VIEW:
            g_value_set_object(value, main_window_get_webview_tab_view(self));
            break;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        case PROP_READER_TEMPLATE_SCRIPT:
            g_value_set_boxed(value, main_window_get_reader_template_script(self));
            break;
#endif
        case PROP_PROFILE_DATA_HOLDER:
            g_value_set_object(value, self->profile_data_holder);
            break;
        case PROP_WEB_VIEW_FACTORY:
            g_value_set_pointer(
                value, orion_app_get_web_view_factory(*self->wrapper.profile_world).lock().get());
            break;
        case PROP_URI:
            {
                OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
                if(view)
                {
                    orion::Uri uri = orion_webview_tab_view_get_visual_uri(view);
                    g_value_set_string(value, uri.uri().c_str());
                }
            }
            break;
        case PROP_TLS_STATUS:
            {
                OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
                if(view)
                {
                    g_object_get_property(G_OBJECT(view), "tls-status", value);
                }
                else
                {
                    g_value_set_int64(value, gint64(orion::TlsStatus::none));
                }
            }
            break;
        case PROP_BACK_LIST:
            {
                OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
                if(view)
                {
                    g_object_get_property(G_OBJECT(view), "back-list", value);
                }
                else
                {
                    g_value_set_boxed(value, NULL);
                }
            }
            break;
        case PROP_FORWARD_LIST:
            {
                OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
                if(view)
                {
                    g_object_get_property(G_OBJECT(view), "forward-list", value);
                }
                else
                {
                    g_value_set_boxed(value, NULL);
                }
            }
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
            break;
    }
}

static MainWindow*
main_window_new_internal(
    GApplication* app, orion::ProfileId profile_id, orion::WindowId window_id,
    orion::PrivateMode private_mode, MainWindowNewFromBackendCb* done_cb = nullptr)
{
	MainWindow* win = nullptr;
    if(done_cb)
    {
        win = MAIN_WINDOW(g_object_new(MAIN_WINDOW_TYPE,
            "application", app,
            "profile-id", profile_id.value, // additional property to get this value to main_window_init()
            "done-cb", done_cb, //this takes ownership of the raw pointer
            "window-id", window_id.value,
            "private-mode", static_cast<gint64>(private_mode),
            NULL
        ));
    }
    else
    {
        win = MAIN_WINDOW(g_object_new(MAIN_WINDOW_TYPE,
            "application", app,
            "profile-id", profile_id.value, // additional property to get this value to main_window_init()
            "window-id", window_id.value,
            "private-mode", static_cast<gint64>(private_mode),
            NULL
        ));
    }

    orion::log_verbose("main_window_new_internal: creating window_id=%lld ui_window=%p",
        window_id.value, win
    );

    orion::UiWindowId ui_window_id = static_cast<orion::UiWindowId>(win);
    global_core_api->set_window_id_for_ui_window(ui_window_id, window_id);
    
    // we are creating a separate UI window, so its window_id is the owner of the UI window
    global_core_api->set_owner_for_ui_window(ui_window_id, window_id);

    if (private_mode == orion::PrivateMode::yes) {
        win->wrapper.space_ids = { window_id };
    } else {
        win->wrapper.space_ids = window_spaces_load(profile_id, window_id);
    }
    if (win->sidebar) {
        sidebar_refresh_workspaces(win->sidebar);
    }

    orion::UpdateWindowQuery query{
        .id = window_id,
        .has_ui_window = true,
        .update_has_ui_window = true,
    };
    global_core_api->update_window(query, [](orion::Error err){
        VERIFY_LOG(err);
    });
    
    return win;   
}

MainWindow*
main_window_new(GApplication* app, orion::ProfileId profile_id, orion::WindowId window_id,
    orion::PrivateMode private_mode)
{
	MainWindow* win = main_window_new_internal(app, profile_id, window_id, private_mode);
    return win;
}

// done_cb takes MainWindow* as parameter as a convenience for the caller
MainWindow*
main_window_new_from_backend(
    GApplication* app, orion::ProfileId profile_id, orion::WindowId window_id,
    orion::PrivateMode private_mode, MainWindowNewFromBackendCb done_cb)
{
    MainWindow* win = main_window_new_internal(
        app,
        profile_id,
        window_id,
        private_mode,
        done_cb ? new MainWindowNewFromBackendCb(std::move(done_cb)) : nullptr
    );
    return win;
}

orion::TabId
main_window_get_current_tab_id(MainWindow* win)
{
    AdwTabView* view = orion_webview_tab_view_get_actual_view(main_window_get_webview_tab_view(win));
    AdwTabPage* page = adw_tab_view_get_selected_page(view);
    if (!page) {
        orion::log_warning("main_window_get_current_tab_id: no selected page");
        return orion::TabId(0);
    }
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    return orion_webview_tab_container_get_id(container);
}

static void
try_unsuspend_window(orion::WindowId window_id)
{
    global_core_api->get_windows({window_id}, [window_id](orion::GetWindowsReply reply){
        VERIFY_LOG(reply.err);
        if (reply.windows.empty()) {
            orion::log_error("try_unsuspend_window: window not found");
            return;
        }
        const orion::WindowDto& window = reply.windows.at(0);
        if (window.is_suspended) {
            orion::UpdateWindowQuery query{};
            query.id = window_id;
            query.is_suspended = false;
            query.update_is_suspended = true;
            global_core_api->update_window(query, [window_id](orion::Error err){
                VERIFY_LOG(err);
            });
        }
    });
}

void
main_window_switch_to_window_id_in_place(MainWindow* win, orion::WindowId window_id)
{
    g_object_set(G_OBJECT(win), "window-id", window_id.value, NULL);

    // update selected window id in backend if main window is active
    if (win->is_active) {
        orion::SetSelectedWindowIdQuery query{
            .profile_id = main_window_get_current_profile_id(win),
            .window_id = window_id,
        };
        global_core_api->set_selected_window_id(query, [](orion::Error err){
            VERIFY_LOG(err);
        });
    }

    // mark the window as not suspended if needed
    try_unsuspend_window(window_id);
}

const std::vector<orion::WindowId>&
main_window_get_space_ids(MainWindow* self)
{
    static const std::vector<orion::WindowId> kEmpty;
    if (!self) return kEmpty;
    if (self->wrapper.space_ids.empty() && self->wrapper.window_id.value != 0) {
        self->wrapper.space_ids.push_back(self->wrapper.window_id);
    }
    return self->wrapper.space_ids;
}

void
main_window_add_space(MainWindow* self, orion::WindowId space_id)
{
    if (!self || space_id.value == 0) return;
    if (std::find(self->wrapper.space_ids.begin(), self->wrapper.space_ids.end(), space_id) ==
        self->wrapper.space_ids.end())
    {
        self->wrapper.space_ids.push_back(space_id);
    }
    if (self->private_mode == orion::PrivateMode::no) {
        orion::WindowId owner_id = global_core_api->get_owner_window_id_for_ui_window(
            static_cast<orion::UiWindowId>(self));
        if (owner_id.value == 0) owner_id = self->wrapper.space_ids.front();
        window_spaces_save(self->wrapper.profile_id, owner_id, self->wrapper.space_ids);
    }
    if (self->sidebar) {
        sidebar_refresh_workspaces(self->sidebar);
    }
}

void
main_window_remove_space(MainWindow* self, orion::WindowId space_id)
{
    if (!self || space_id.value == 0) return;
    auto& ids = self->wrapper.space_ids;
    auto it = std::find(ids.begin(), ids.end(), space_id);
    if (it == ids.end()) return;
    ids.erase(it);

    orion::UiWindowId ui_window_id = static_cast<orion::UiWindowId>(self);
    orion::WindowId owner_id = global_core_api->get_owner_window_id_for_ui_window(ui_window_id);

    if (space_id == owner_id && !ids.empty()) {
        orion::WindowId new_owner = ids.front();
        global_core_api->set_owner_for_ui_window(ui_window_id, new_owner);
        self->wrapper.owner_space_promoted = true;

        orion::UpdateWindowQuery promote_q{};
        promote_q.id = new_owner;
        promote_q.has_ui_window = true;
        promote_q.update_has_ui_window = true;
        global_core_api->update_window(promote_q, [](orion::Error err) { VERIFY_LOG(err); });

        if (self->private_mode == orion::PrivateMode::no) {
            window_spaces_erase(self->wrapper.profile_id, owner_id);
            window_spaces_save(self->wrapper.profile_id, new_owner, ids);
        }
    } else if (self->private_mode == orion::PrivateMode::no && owner_id.value != 0) {
        window_spaces_save(self->wrapper.profile_id, owner_id, ids);
    }

    if (self->wrapper.window_id == space_id && !ids.empty()) {
        main_window_switch_to_window_id_in_place(self, ids.front());
    }

    if (self->sidebar) {
        sidebar_refresh_workspaces(self->sidebar);
    }
}

void
main_window_prune_spaces(MainWindow* self, const std::vector<orion::WindowId>& valid_ids)
{
    if (!self) return;
    auto& ids = self->wrapper.space_ids;
    const size_t before = ids.size();
    std::erase_if(ids, [&](orion::WindowId id) {
        return std::find(valid_ids.begin(), valid_ids.end(), id) == valid_ids.end();
    });
    if (ids.empty() && self->wrapper.window_id.value != 0) {
        ids.push_back(self->wrapper.window_id);
    }
    if (ids.size() != before && self->private_mode == orion::PrivateMode::no) {
        orion::WindowId owner_id = global_core_api->get_owner_window_id_for_ui_window(
            static_cast<orion::UiWindowId>(self));
        if (owner_id.value != 0) {
            window_spaces_save(self->wrapper.profile_id, owner_id, ids);
        }
    }
}

void
main_window_set_main_menu_model(MainWindow* self, GMenuModel* model)
{
    self->main_menu_model = model;
}

GMenuModel*
main_window_get_main_menu_model(MainWindow* self)
{
    return self->main_menu_model;
}

void
main_window_set_recently_bookmarked_menu(MainWindow* self, GMenu* menu)
{
    self->recently_bookmarked_menu = menu;
}

GMenu*
main_window_get_recently_bookmarked_menu(MainWindow* self)
{
    return self->recently_bookmarked_menu;
}

void
main_window_set_recently_bookmarked_change_observer(MainWindow* self, orion::ObserverId id)
{
    self->wrapper.recently_bookmarked_change_observer = id;
}

orion::ObserverId
main_window_get_recently_bookmarked_change_observer(MainWindow* self)
{
    return self->wrapper.recently_bookmarked_change_observer;
}

void
main_window_set_all_folders_change_observer(MainWindow* self, orion::ObserverId id)
{
    self->wrapper.all_folders_change_observer = id;
}

orion::ObserverId
main_window_get_all_folders_change_observer(MainWindow* self)
{
    return self->wrapper.all_folders_change_observer;
}

void
main_window_set_all_bookmarked_change_observer(MainWindow* self, orion::ObserverId id)
{
    self->wrapper.all_bookmarked_change_observer = id;
}

orion::ObserverId
main_window_get_all_bookmarked_change_observer(MainWindow* self)
{
    return self->wrapper.all_bookmarked_change_observer;
}

void
main_window_set_all_bookmarks_section(MainWindow* self, GMenu* section)
{
    self->all_bookmarks_section = section;
}

GMenu*
main_window_get_all_bookmarks_section(MainWindow* self)
{
    return self->all_bookmarks_section;
}

HeaderBar*
main_window_get_header_bar(MainWindow* self)
{
    return self->header_bar;
}

EraseElementsBar*
main_window_get_erase_elements_bar(MainWindow* self)
{
    return self->erase_elements_bar;
}

ProfileDataHolder*
main_window_get_profile_data_holder(MainWindow* self)
{
    return self->profile_data_holder;
}


static void
setup_context_menu(GtkBuilder* builder, MainWindow* win, GtkPopoverMenu** popover_out, const char* object_name)
{
	GMenuModel* context_menu = G_MENU_MODEL(gtk_builder_get_object(builder, object_name));
	GtkWidget* popover = gtk_popover_menu_new_from_model_full(context_menu, GTK_POPOVER_MENU_NESTED);
	gtk_widget_set_parent(popover, GTK_WIDGET(win));
	*popover_out = GTK_POPOVER_MENU(popover);
}

static GMenu*
create_address_bar_context_menu(MainWindow* win)
{
    GMenu* menu = g_menu_new();

    {
        GMenu* section = g_menu_new();
        defer([section]{ g_object_unref(section); });
        g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
        orion::gtk::menu_append_item(section, _("Copy"), "win.copy-page-url");
        orion::gtk::menu_append_item(section, _("Paste and Go"), "win.paste-and-go");
        orion::gtk::menu_append_item(
            section, _("Create QR Code for This Page"), "win.create-qr-code-for-this-page");
    }

    {
        GMenu* section = g_menu_new();
        defer([section]{ g_object_unref(section); });
        g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
        orion::gtk::menu_append_item(section, _("Add Bookmark…"), "win.add-bookmark");
    }

    {
        GMenu* section = g_menu_new();
        defer([section]{ g_object_unref(section); });
        g_menu_append_section(menu, NULL, G_MENU_MODEL(section));

        std::string website = main_window_get_current_website(win);
        std::string label = website.empty()
            ? _("Settings for This Website")
            : orion::text::translatef(_("Settings for %1$s"), website.c_str());
        orion::gtk::menu_append_item(section, label, "win.settings-for-current-page");
    }

    return menu;
}

static void
show_address_bar_context_menu(
    MainWindow* win, GtkGestureClick* click, gdouble x, gdouble y, GtkPopoverMenu** popover_out,
    GtkWidget* pointing_widget)
{
    GMenu* menu = create_address_bar_context_menu(win);
    defer([menu]{ g_object_unref(menu); });

    if (*popover_out) {
        gtk_widget_unparent(GTK_WIDGET(*popover_out));
    }

    GtkWidget* popover = gtk_popover_menu_new_from_model_full(
        G_MENU_MODEL(menu), GTK_POPOVER_MENU_NESTED);
    gtk_widget_set_parent(popover, GTK_WIDGET(win));

    *popover_out = GTK_POPOVER_MENU(popover);

    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper click_weak(click);
    orion::gtk::WeakRefWrapper pointing_widget_weak(pointing_widget);
    orion::gtk::WeakRefWrapper popover_weak(popover);

    // We must dispatch button_released_handler asynchronously to avoid measurement issues
    // resulting in force vertical scroll bar in the context menu
    global_core_api->async([win_weak,click_weak,pointing_widget_weak,popover_weak,x,y]{
        auto win_strong = win_weak.lock();
        if (!win_strong) return;
        MainWindow* win = MAIN_WINDOW(win_strong.get());

        auto click_strong = click_weak.lock();
        if (!click_strong) return;
        GtkGestureClick* click = GTK_GESTURE_CLICK(click_strong.get());

        auto pointing_widget_strong = pointing_widget_weak.lock();
        if (!pointing_widget_strong) return;
        GtkWidget* pointing_widget = GTK_WIDGET(pointing_widget_strong.get());

        auto popover_strong = popover_weak.lock();
        if (!popover_strong) return;
        GtkPopoverMenu* popover = GTK_POPOVER_MENU(popover_strong.get());

        orion::gtk::button_released_handler(
            GTK_WIDGET(win), click, x, y, popover, pointing_widget);
    });
}

static void
on_sidebar_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
	orion::gtk::button_released_handler(
        parent, click, x, y, win->sidebar_button_popover, GTK_WIDGET(header_bar_get_sidebar_button(win->header_bar))
    );
}

static void
on_window_list_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
	orion::gtk::button_released_handler(
        parent, click, x, y, win->window_list_button_popover,
        GTK_WIDGET(header_bar_get_window_list_button(win->header_bar))
    );
}

void
on_profiles_button_icon_selection_box_map(ProfilesIconSelectionBox* self, gpointer user_data)
{
    profiles_icon_selection_bind_to_profile_id(self, main_window_get_current_profile_id(MAIN_WINDOW(user_data)));
}

static void
on_profiles_button_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);

    // recreate the menu (avoids issues with duplicate child names in GtkStack)
    GMenu* menu = g_menu_new();
    defer([menu]{ g_object_unref(menu); });

    gtk_popover_menu_set_menu_model(win->profiles_button_popover, G_MENU_MODEL(menu));

    orion::gtk::WeakRefWrapper click_weak(click);
    orion::gtk::WeakRefWrapper win_weak(win);

    recreate_profiles_menu(menu, profile_id, win, [x,y,click_weak,win_weak](){
        auto click_strong = click_weak.lock();
        if (!click_strong) return;
        GtkGestureClick* click = GTK_GESTURE_CLICK(click_strong.get());

        auto win_strong = win_weak.lock();
        if (!win_strong) return;
        MainWindow* win = MAIN_WINDOW(win_strong.get());

        GtkWidget* profiles_button = GTK_WIDGET(header_bar_get_profiles_button(win->header_bar));

        ProfilesIconSelectionBox* icon_selection = profiles_icon_selection_box_new();

        g_signal_connect(icon_selection, "map", G_CALLBACK(on_profiles_button_icon_selection_box_map), win);
        cirruskit::popover_menu_add_child_recursive(
            win->profiles_button_popover, GTK_WIDGET(icon_selection), "profiles_icon_selection"
        );

        // using orion::gtk::button_released_handler could cause positioning issues with the popover
	    orion::gtk::button_released_handler_manual_pos(click, win->profiles_button_popover, profiles_button);
    });
}

static void
on_address_focus_mode_button_secondary_released(
    GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
    show_address_bar_context_menu(
        win, click, x, y, &win->address_focus_mode_button_popover,
        GTK_WIDGET(header_bar_get_address_focus_mode_button(win->header_bar)));
}

static GMenu*
create_reader_mode_button_context_menu(MainWindow* win)
{
    GMenu* menu = g_menu_new();

    {
        GMenu* section = g_menu_new();
        defer([section]{ g_object_unref(section); });
        g_menu_append_section(menu, NULL, G_MENU_MODEL(section));

        std::string website = main_window_get_current_website(win);
        std::string label = orion::text::translatef(
            _("Automatically Use Reader Mode on “%1$s”"), website.c_str());
        orion::gtk::menu_append_item(section, label, "win.toggle-reader");
    }

    {
        GMenu* section = g_menu_new();
        defer([section]{ g_object_unref(section); });
        g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
        orion::gtk::menu_append_action_with_int64_target(
            section, _("Reader Mode Websites Preferences…"), "win.orion-settings-on-page", 8);
    }

    return menu;
}

static void
on_reader_mode_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);

    GMenu* menu = create_reader_mode_button_context_menu(win);
    defer([menu]{ g_object_unref(menu); });

    if (win->reader_mode_button_popover) {
        gtk_widget_unparent(GTK_WIDGET(win->reader_mode_button_popover));
    }

    win->reader_mode_button_popover = GTK_POPOVER_MENU(
        gtk_popover_menu_new_from_model_full(G_MENU_MODEL(menu), GTK_POPOVER_MENU_SLIDING));
    gtk_widget_set_parent(GTK_WIDGET(win->reader_mode_button_popover), GTK_WIDGET(win));

    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper click_weak(click);

    // We must dispatch button_released_handler asynchronously to avoid measurement issues
    // resulting in force vertical scroll bar in the context menu
    global_core_api->async([win_weak,click_weak,x,y]{
        auto win_strong = win_weak.lock();
        if (!win_strong) return;
        MainWindow* win = MAIN_WINDOW(win_strong.get());

        auto click_strong = click_weak.lock();
        if (!click_strong) return;
        GtkGestureClick* click = GTK_GESTURE_CLICK(click_strong.get());
        GtkWidget* pointing_widget = GTK_WIDGET(header_bar_get_reader_mode_button(win->header_bar));

        orion::gtk::button_released_handler(
            GTK_WIDGET(win), click, x, y, win->reader_mode_button_popover, pointing_widget);
    });
}

static void
on_rss_feeds_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
    show_address_bar_context_menu(
        win, click, x, y, &win->rss_feeds_button_popover,
        GTK_WIDGET(header_bar_get_rss_feeds_button(win->header_bar)));
}

static void
on_certificates_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
    show_address_bar_context_menu(
        win, click, x, y, &win->certificates_button_popover,
        GTK_WIDGET(header_bar_get_certificates_button(win->header_bar)));
}

static void
on_address_entry_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
    show_address_bar_context_menu(
        win, click, x, y, &win->address_entry_popover,
        GTK_WIDGET(header_bar_get_address_entry(win->header_bar)));
}

static void
on_reload_page_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
	orion::gtk::button_released_handler(
        parent, click, x, y, win->reload_page_button_popover,
        GTK_WIDGET(header_bar_get_reload_page_button(win->header_bar))
    );
}

static void
on_new_tab_button_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);

    GtkPopoverMenu* popover_menu = header_bar_get_new_tab_button_popover_menu(win->header_bar);

    if (!popover_menu) {
        orion::log_warning("on_new_tab_button_secondary_released: popover menu is NULL");
        return;
    }

    new_tab_button_context_menu(click, x, y, popover_menu);
}

static void
on_share_button_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
	gint id = gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(click));

	orion::log_debug("on_share_button_released: id=%d", id);

	switch (id) {
		case GDK_BUTTON_PRIMARY:   // left-click
			orion::gtk::button_released_handler(
                parent, click, x, y, win->share_button_popover,
                GTK_WIDGET(header_bar_get_share_button(win->header_bar))
            );
			break;
	}
}

static void
on_toolbar_box_secondary_released(GtkWidget* parent, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    MainWindow* win = MAIN_WINDOW(parent);
    orion::gtk::button_released_handler(parent, click, x, y, win->toolbar_box_popover, GTK_WIDGET(win->header_bar));
}

static void
setup_context_menus(MainWindow* win)
{
	GtkBuilder* builder = gtk_builder_new_from_resource(GRESOURCE_PREFIX "/src/window/main_window_context_menus.ui");
    defer([builder]{ g_object_unref(builder); });

	setup_context_menu(builder, win, &win->sidebar_button_popover, "show_sidebar_context_menu");
	setup_context_menu(builder, win, &win->window_list_button_popover, "window_list_button_context_menu");
	setup_context_menu(builder, win, &win->reload_page_button_popover, "reload_button_context_menu");
	setup_context_menu(builder, win, &win->share_button_popover, "share_button_menu"); // left-click
	setup_context_menu(builder, win, &win->page_content_box_popover, "page_context_menu");
    setup_context_menu(builder, win, &win->toolbar_box_popover, "toolbar_context_menu");

    //TODO: improve size allocation to do a proper size request upon opening
    GMenu* profiles_menu = g_menu_new();
    defer([profiles_menu]{ g_object_unref(profiles_menu); });

    GtkWidget* popover = gtk_popover_menu_new_from_model_full(G_MENU_MODEL(profiles_menu), GTK_POPOVER_MENU_SLIDING);
    win->profiles_button_popover = GTK_POPOVER_MENU(popover);

    // Do not use MainWindow as profiles button popover's parent - it would cause issues
    // with popover's size allocation. Do not use profiles button as popover's parent
    // directly because the button is styled and its styling would interfere with styling
    // of the popover. Use for example header bar's profiles button box instead.
    GtkWidget* parent = GTK_WIDGET(header_bar_get_profiles_button_box(win->header_bar));
    gtk_widget_set_parent(GTK_WIDGET(win->profiles_button_popover), parent);

    gtk_popover_set_cascade_popdown(GTK_POPOVER(win->profiles_button_popover), FALSE);

    win->profiles_list_menu = g_menu_new();
    g_menu_insert_section(G_MENU(gtk_popover_menu_get_menu_model(win->profiles_button_popover)),
        1, NULL, G_MENU_MODEL(win->profiles_list_menu));

    win->current_profile_menu = G_MENU(gtk_builder_get_object(builder, "current_profile_menu"));
    win->profile_windows_submenu = G_MENU(gtk_builder_get_object(builder, "profile_windows_submenu"));
}

void
main_window_close_all_windows(MainWindow* self)
{
    //get profile id
    orion::ProfileId profile_id = self->wrapper.profile_id;
    orion::profile::quit(profile_id);
}

void
main_window_close(MainWindow* self)
{
    gtk_window_close(GTK_WINDOW(self));
}

static gboolean
main_window_close_request(GtkWindow* self)
{
    return false;
}

static void
main_window_finalize(GObject* object)
{
    MainWindow* self = MAIN_WINDOW(object);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    g_clear_pointer(&self->reader_template_script, webkit_user_script_unref);
#endif

    orion::ProfileId profile_id = self->wrapper.profile_id;

    // TODO: These ref counts should all be 1 at this point, otherwise we have a memory leak
    if (self->all_bookmarks_section) {
        orion::log_verbose("main_window_finalize: all_bookmarks_section.ref_count=%u",
            G_OBJECT(self->all_bookmarks_section)->ref_count
        );
    }
    if (self->recently_bookmarked_menu) {
        orion::log_verbose("main_window_finalize: recently_bookmarked_menu.ref_count=%u",
            G_OBJECT(self->recently_bookmarked_menu)->ref_count
        );
    }

    global_core_api->profiles_change().clear_observer(&self->wrapper.profiles_change_observer);
    global_core_api->windows_change().clear_observer(&self->wrapper.windows_change_observer);
    global_core_api->bookmarks_change().clear_observer(&self->wrapper.bookmarks_change_observer);

    delete self->wrapper.tab_view_map;
    delete self->wrapper.programmable_button_shortcut_map;


    // Capture the window id and per-window spaces before destroying the wrapper
    orion::WindowId window_id = self->wrapper.window_id;
    orion::PrivateMode private_mode = self->private_mode;
    std::vector<orion::WindowId> space_ids = self->wrapper.space_ids;
    bool owner_space_promoted = self->wrapper.owner_space_promoted;

    orion::UiWindowId ui_window_id = static_cast<orion::UiWindowId>(self);

    // For unsaved tab groups, the current window_id is always the same as owner_window_id but for
    // saved tab groups, the owner can be a different backend window.
    orion::WindowId owner_window_id = global_core_api->get_owner_window_id_for_ui_window(ui_window_id);

    orion::settings::AppOpensWith app_opens_with = orion::profile::get_app_opens_with(profile_id);

    orion::log_verbose(
        "main_window_finalize: window_id=%lld owner_window_id=%lld private=%d app_opens_with=%d ptr=%p",
        window_id.value, owner_window_id.value, static_cast<int>(private_mode), static_cast<int>(app_opens_with), self
    );

    OrionApp* app = ORION_APP(g_application_get_default());
    orion::gtk::WeakRefWrapper app_weak(app);
    bool has_windows_for_profile = orion::profile::has_windows_for_profile(profile_id);

    orion::profile::should_preserve_windows_on_quit(profile_id);

    bool should_clear_session =
           app_opens_with == orion::settings::AppOpensWith::new_private_window
        || app_opens_with == orion::settings::AppOpensWith::new_window
        || app_opens_with == orion::settings::AppOpensWith::not_set;
    
    bool should_close_window = should_clear_session || (
           app_opens_with == orion::settings::AppOpensWith::all_non_private_windows_from_last_session
        && private_mode == orion::PrivateMode::yes
    );

    if (should_close_window) {
        std::vector<orion::WindowId> delete_space_ids;
        for (orion::WindowId sid : space_ids) {
            if (sid.value != 0 && (sid != owner_window_id || owner_space_promoted)) {
                delete_space_ids.push_back(sid);
            }
        }
        if (!delete_space_ids.empty()) {
            orion::log_verbose(
                "main_window_finalize: deleting %zu per-window spaces for owner %lld",
                delete_space_ids.size(), owner_window_id.value);
            global_core_api->delete_windows(delete_space_ids, [](orion::Error err){VERIFY_LOG(err);});
        }
        if (!owner_space_promoted) {
            orion::log_verbose("main_window_finalize: closing backend window %lld", owner_window_id.value);
            global_core_api->close_window(owner_window_id, [](orion::Error err){VERIFY_LOG(err);});
        }
        if (private_mode == orion::PrivateMode::no) {
            window_spaces_erase(profile_id, owner_window_id);
        }
    }
    orion::profile::on_window_finalized(profile_id, window_id, has_windows_for_profile);
    global_core_api->unregister_ui_window(ui_window_id);

    int64_t main_window_count = global_core_api->unref_ui_window();
    if (main_window_count == 0) {
        orion::log_verbose("main_window_finalize(): no more main windows, quitting application");
        orion_app_quit();
    }

    std::destroy_at(&self->wrapper);
    G_OBJECT_CLASS(main_window_parent_class)->finalize(object);
}

static void
main_window_dispose(GObject* object)
{
    MainWindow* self = MAIN_WINDOW(object);

    g_clear_object(&self->card_blur_cache);
    self->card_blur_fingerprint = 0;
    self->card_blur_w = 0.0f;
    self->card_blur_h = 0.0f;
    self->card_blur_dark = FALSE;

    if (self->pending_sidebar_visibility_tick_id != 0 && self->overlay_split_view) {
        gtk_widget_remove_tick_callback(
            GTK_WIDGET(self->overlay_split_view),
            self->pending_sidebar_visibility_tick_id);
        self->pending_sidebar_visibility_tick_id = 0;
    }
    if (self->initial_sidebar_sync_idle_id != 0) {
        g_source_remove(self->initial_sidebar_sync_idle_id);
        self->initial_sidebar_sync_idle_id = 0;
    }
    g_clear_handle_id(&self->initial_address_focus_timer_id, g_source_remove);

    if (self->tab_overview_close_timer_id != 0) {
        g_source_remove(self->tab_overview_close_timer_id);
        self->tab_overview_close_timer_id = 0;
    }
    if (self->tab_overview_open_settle_timer_id != 0) {
        g_source_remove(self->tab_overview_open_settle_timer_id);
        self->tab_overview_open_settle_timer_id = 0;
    }
    if (self->tab_overview_stagger_timer_id != 0) {
        g_source_remove(self->tab_overview_stagger_timer_id);
        self->tab_overview_stagger_timer_id = 0;
    }
    if (self->tab_overview_layer_watched && self->tab_overview_layer_unmap_handler_id != 0) {
        g_signal_handler_disconnect(self->tab_overview_layer_watched, self->tab_overview_layer_unmap_handler_id);
        self->tab_overview_layer_unmap_handler_id = 0;
        self->tab_overview_layer_watched = nullptr;
    }

    if (self->wrapper.trackpad_gestures) {
        self->wrapper.trackpad_gestures->dispose();
        self->wrapper.trackpad_gestures.reset();
    }
    
    gtk_widget_insert_action_group(GTK_WIDGET(self), "profile", NULL);

    g_clear_pointer(&self->sidebar_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->window_list_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->profiles_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->address_focus_mode_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->reader_mode_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->rss_feeds_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->certificates_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->address_entry_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->reload_page_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->share_button_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->page_content_box_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->toolbar_box_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->privacy_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->rss_feeds_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->page_tweaks_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->save_window_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->reader_mode_unavailable_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->downloads_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->window_list_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->tabbar_tab_popover, orion::gtk::widget_unparent_wrapper);

    g_clear_pointer(&self->reader_mode_enabled_watch, gtk_expression_watch_unwatch);

    if(self->profile_data_holder)
    {
        orion_app_unref_profile_data_holder(self->wrapper.profile_id);
        self->profile_data_holder = NULL;
    }
	
    g_clear_object(&self->profiles_list_menu);

    orion::log_verbose("tab_view_map: deleting tab view map with %zu entries", self->wrapper.tab_view_map->size());
    for (const auto& [_, tab_view] : *self->wrapper.tab_view_map) {
        g_object_unref(tab_view);
    }
    self->wrapper.tab_view_map->clear();
    self->wrapper.programmable_button_shortcut_map->clear();

    G_OBJECT_CLASS(main_window_parent_class)->dispose(G_OBJECT(self));
}

static std::string
get_profile_icon_label_markup(orion::settings::ProfilesButtonStyle style, const orion::ProfileDto& profile)
{
    switch (style) {
        case orion::settings::ProfilesButtonStyle::show_name_only:
            return "<span font='Sans 10'>" + profile.name + "</span>";
        case orion::settings::ProfilesButtonStyle::show_icon_and_name:
            return profile.icon_name + " <span font='Sans 10'>" + profile.name + "</span>";
        default:
            return profile.icon_name;
    }
}

static void
refresh_profile_icon_label(MainWindow* win)
{
    GtkButton* profiles_button = header_bar_get_profiles_button(win->header_bar);
    GtkLabel* profile_icon_label = GTK_LABEL(gtk_button_get_child(profiles_button));

    orion::gtk::WeakRefWrapper profile_icon_label_weak(profile_icon_label);
    global_core_api->get_profiles({win->wrapper.profile_id}, [profile_icon_label_weak](orion::GetProfilesReply reply){
        VERIFY_LOG(reply.err);

        if (reply.profiles.empty()) {
            orion::log_error("MainWindow refresh_profile_icon_label: profile id does not exist");
            return;
        }

        orion::ProfileDto profile = reply.profiles.at(0);

        global_core_api->get_setting(profile.id, orion::settings::appearance::profiles_button_style,
            [profile_icon_label_weak,profile](orion::GetSettingReply<orion::settings::ProfilesButtonStyle> reply){
                VERIFY_LOG(reply.err);
                orion::settings::ProfilesButtonStyle style = reply.value;
               
                auto profile_icon_label_strong = profile_icon_label_weak.lock();
                if (!profile_icon_label_strong) return;
                GtkLabel* profile_icon_label = GTK_LABEL(profile_icon_label_strong.get());

                std::string label = get_profile_icon_label_markup(style, profile);

                //TODO: possibly sanity check this
                gtk_label_set_markup(profile_icon_label, label.c_str());
            });
    });
}

// Respects the current borderless (fullscreen) state of the window
static gboolean
main_window_get_auto_show_sidebar_in_current_screen_mode(MainWindow* self)
{
    // New Kagi policy: always use the same setting for auto-show-sidebar regardless of fullscreen state
    return orion::gtk::get_boolean_action_state(G_ACTION_MAP(self), "auto-show-sidebar");
    
    // return main_window_get_is_borderless(self)
    //     ? orion::gtk::get_boolean_action_state(G_ACTION_MAP(self), "auto-show-sidebar-in-fullscreen")
    //     : orion::gtk::get_boolean_action_state(G_ACTION_MAP(self), "auto-show-sidebar");
}

static gboolean
deferred_apply_sidebar_visibility_tick(GtkWidget* widget, GdkFrameClock* /*clock*/, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    if (!self || !self->overlay_split_view) {
        return G_SOURCE_REMOVE;
    }
    if (gtk_widget_get_mapped(widget) && gtk_widget_get_width(widget) <= 0) {
        return G_SOURCE_CONTINUE;
    }
    self->pending_sidebar_visibility_tick_id = 0;
    adw_overlay_split_view_set_show_sidebar(self->overlay_split_view, self->pending_sidebar_visible);
    return G_SOURCE_REMOVE;
}

static void
apply_overlay_split_view_sidebar_state(
    AdwOverlaySplitView* split_view,
    gboolean set_collapsed,
    gboolean collapsed,
    gboolean show_sidebar,
    gboolean animate)
{
    if (!split_view) return;
    GtkWidget* split = GTK_WIDGET(split_view);
    if (!animate && gtk_widget_get_mapped(split)) {
        GtkSettings* settings = gtk_widget_get_settings(split);
        gboolean prev_anim = TRUE;
        if (settings) {
            g_object_get(settings, "gtk-enable-animations", &prev_anim, NULL);
            if (prev_anim) {
                g_object_set(settings, "gtk-enable-animations", FALSE, NULL);
            }
        }
        if (set_collapsed) {
            adw_overlay_split_view_set_collapsed(split_view, collapsed);
        }
        adw_overlay_split_view_set_show_sidebar(split_view, show_sidebar);
        if (settings && prev_anim) {
            g_object_set(settings, "gtk-enable-animations", TRUE, NULL);
        }
        return;
    }
    if (set_collapsed) {
        adw_overlay_split_view_set_collapsed(split_view, collapsed);
    }
    adw_overlay_split_view_set_show_sidebar(split_view, show_sidebar);
}

static gboolean
finish_initial_sidebar_sync_idle(gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    self->initial_sidebar_sync_idle_id = 0;
    self->initial_sidebar_sync_done = TRUE;
    return G_SOURCE_REMOVE;
}

static void
main_window_maybe_finish_initial_sidebar_sync(MainWindow* self)
{
    if (!self || self->initial_sidebar_sync_done) return;
    if (!self->initial_show_sidebar_loaded || !self->initial_tab_layout_loaded) return;
    if (self->initial_sidebar_sync_idle_id == 0) {
        self->initial_sidebar_sync_idle_id = g_idle_add_full(
            G_PRIORITY_LOW, finish_initial_sidebar_sync_idle, self, nullptr);
    }
}

// Does not persist the setting
static void
change_sidebar_visibility(MainWindow* self, gboolean is_visible, gboolean animate = TRUE)
{
    GtkWidget* split = GTK_WIDGET(self->overlay_split_view);
    if (self->pending_sidebar_visibility_tick_id != 0) {
        gtk_widget_remove_tick_callback(split, self->pending_sidebar_visibility_tick_id);
        self->pending_sidebar_visibility_tick_id = 0;
    }

    if (!animate) {
        // Cold-launch initial sync: snap cleanly to the final open/closed state with zero slide-in glitch
        apply_overlay_split_view_sidebar_state(
            self->overlay_split_view, FALSE, FALSE, is_visible, FALSE);
    } else if (gtk_widget_get_mapped(split) && gtk_widget_get_width(split) <= 0) {
        // Guard against Libadwaita's AdwOverlaySplitView NaN spring-animation bug
        // when show-sidebar toggles on a mapped split view before its first allocation.
        self->pending_sidebar_visible = is_visible;
        self->pending_sidebar_visibility_tick_id =
            gtk_widget_add_tick_callback(split, deferred_apply_sidebar_visibility_tick, self, nullptr);
    } else {
        adw_overlay_split_view_set_show_sidebar(self->overlay_split_view, is_visible);
    }

    gboolean auto_show_sidebar = main_window_get_auto_show_sidebar_in_current_screen_mode(self);

    // Show the top-bar sidebar button only when the full-height sidebar is collapsed (or in auto-show mode)
    header_bar_set_sidebar_button_visible(self->header_bar, auto_show_sidebar || !is_visible);
}

// Persists the setting
void
main_window_set_show_sidebar_setting(MainWindow* self, gboolean show_sidebar)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);

    // Persist show_sidebar setting state
    global_core_api->set_setting(profile_id, orion::settings::appearance::show_sidebar, show_sidebar,
        [](orion::SetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
        }
    );
}

// Persists the setting
void
main_window_toggle_show_sidebar_setting(MainWindow* self)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);

    // Persist show_sidebar setting state
    global_core_api->toggle_setting(profile_id, orion::settings::appearance::show_sidebar,
        [profile_id](orion::SetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);

            if (reply.new_value) {
                global_core_api->set_setting(profile_id, orion::settings::appearance::auto_show_sidebar, false,
                    [](orion::SetSettingReply<bool> reply){
                        VERIFY_LOG(reply.err);
                    }
                );
            }
        }
    );
}

static void
main_window_sync_sidebar(MainWindow* self)
{
    const gboolean animate = self->initial_sidebar_sync_done;

    if (self->webkit_fullscreen) {
        // Fullscreen was triggered from WebKit, always hide sidebar
        change_sidebar_visibility(self, FALSE, animate);
        return;
    }

    gboolean show_sidebar = orion::gtk::get_boolean_action_state(G_ACTION_MAP(self), "toggle-sidebar");
    gboolean auto_show_sidebar = main_window_get_auto_show_sidebar_in_current_screen_mode(self);

    if (!animate) {
        GtkWidget* split = GTK_WIDGET(self->overlay_split_view);
        if (self->pending_sidebar_visibility_tick_id != 0) {
            gtk_widget_remove_tick_callback(split, self->pending_sidebar_visibility_tick_id);
            self->pending_sidebar_visibility_tick_id = 0;
        }
        apply_overlay_split_view_sidebar_state(
            self->overlay_split_view, TRUE, auto_show_sidebar, show_sidebar, FALSE);
        header_bar_set_sidebar_button_visible(self->header_bar, auto_show_sidebar || !show_sidebar);
        return;
    }

    adw_overlay_split_view_set_collapsed(self->overlay_split_view, auto_show_sidebar);
    change_sidebar_visibility(self, show_sidebar, TRUE);
}

static void
main_window_on_sidebar_toggled(gpointer user_data, gboolean active)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    self->initial_sidebar_sync_done = TRUE;
    if (self->initial_sidebar_sync_idle_id != 0) {
        g_source_remove(self->initial_sidebar_sync_idle_id);
        self->initial_sidebar_sync_idle_id = 0;
    }
    gboolean auto_show_sidebar = main_window_get_auto_show_sidebar_in_current_screen_mode(self);
    if (!auto_show_sidebar) {
        main_window_set_show_sidebar_setting(self, active);
    }
    change_sidebar_visibility(self, active, TRUE);
}

static void
sync_active_webview_top_inset(MainWindow* self, float explicit_height = -1.0f)
{
    // Keep WebKit top content inset at 0 and viewport cleanly below the seamless
    // page-matched titlebar: WebKitGTK 2.54.3's obscuredContentInsets shrinks the
    // visible/fixed-bottom viewport by top_inset without shifting the bottom edge,
    // leaving a ~48px unpainted white strip at the bottom of webpages.
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT && defined(WEBKIT_HAS_OBSCURED_CONTENT_INSETS)
    (void)explicit_height;
    if (!self || !MAIN_IS_WINDOW(self)) {
        return;
    }

    auto apply_inset = [](OrionWebviewTabContent* content) {
        if (!content) return;
        if (WebKitWebView* wv = orion_webview_tab_content_get_webview(content)) {
            webkit_web_view_set_top_content_inset(wv, 0.0);
        }
        if (WebKitWebView* displayed = orion_webview_tab_content_get_displayed_webview(content)) {
            webkit_web_view_set_top_content_inset(displayed, 0.0);
        }
    };

    if (OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(self)) {
        if (AdwTabView* adw_tv = orion_webview_tab_view_get_actual_view(tab_view)) {
            const int n = adw_tab_view_get_n_pages(adw_tv);
            for (int i = 0; i < n; ++i) {
                AdwTabPage* page = adw_tab_view_get_nth_page(adw_tv, i);
                GtkWidget* child = page ? adw_tab_page_get_child(page) : nullptr;
                if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                    apply_inset(orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(child)));
                } else if (child && ORION_IS_WEBVIEW_TAB_CONTENT(child)) {
                    apply_inset(ORION_WEBVIEW_TAB_CONTENT(child));
                }
            }
        }
    }
    apply_inset(main_window_get_current_tab_content(self));
#else
    (void)self;
    (void)explicit_height;
#endif
}

static void
on_liquid_glass_bar_height_changed(OrionLiquidGlassView* /*view*/, float bar_h, gpointer user_data)
{
    sync_active_webview_top_inset(MAIN_WINDOW(user_data), bar_h);
}

static void
main_window_sync_top_bar_extend(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->main_toolbar_view) {
        return;
    }
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    // Start Page (native GTK custom widget, not WebKitWebView) extends full-bleed
    // behind the floating Liquid Glass titlebar so its wallpaper mixes seamlessly
    // into the top chrome. WebViews keep extend=FALSE (top_content_inset=0) so
    // WebKitGTK builds with obscured-content-insets never leave a bottom dead zone.
    const gboolean extend =
        (content && orion_webview_tab_content_is_on_custom_widget(content)) ? TRUE : FALSE;
    orion_liquid_glass_view_set_extend_content_to_top_edge(self->main_toolbar_view, extend);
}

static void
set_top_bar_visible(MainWindow* self, gboolean is_visible)
{
    orion::log_verbose("set_top_bar_visible: is_visible=%b", is_visible);
    gtk_revealer_set_reveal_child(self->main_ui_revealer, is_visible);

    main_window_sync_top_bar_extend(self);
    sync_active_webview_top_inset(self, 0.0f);

    // Do not do this (it would disrespect the user's system-wide setting):
    // g_object_set(gtk_settings_get_default(), "gtk-enable-animations", TRUE, NULL);

    gboolean animations_enabled{};
    g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &animations_enabled, NULL);

    if (!animations_enabled) {
        orion::log_verbose("set_top_bar_visible: cannot animate visibility change smoothly because system-wide"
            " 'gtk-enable-animations' setting is disabled"
        );
    }
}

static void
main_window_sync_fullscreen_offload(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self)) {
        return;
    }
    OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(self);
    if (!tab_view) {
        return;
    }
    AdwTabView* adw_tv = orion_webview_tab_view_get_actual_view(tab_view);
    if (!adw_tv) {
        return;
    }
    const gboolean is_fullscreen =
        (self->webkit_fullscreen || main_window_get_is_borderless(self)) ? TRUE : FALSE;
    AdwTabPage* selected_page = adw_tab_view_get_selected_page(adw_tv);
    const int n = adw_tab_view_get_n_pages(adw_tv);
    for (int i = 0; i < n; ++i) {
        AdwTabPage* page = adw_tab_view_get_nth_page(adw_tv, i);
        GtkWidget* child = page ? adw_tab_page_get_child(page) : nullptr;
        if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
            const gboolean enable = (is_fullscreen && page == selected_page) ? TRUE : FALSE;
            orion_webview_tab_container_set_fullscreen_offload(
                ORION_WEBVIEW_TAB_CONTAINER(child), enable);
        }
    }
}

void
main_window_restore_active_edge_backgrounds(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->main_toolbar_view) {
        return;
    }
    main_window_sync_top_bar_extend(self);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (content && !orion_webview_tab_content_is_on_custom_widget(content)) {
        WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(content);
        if (wv && ORION_IS_WEBKIT_WEBVIEW(wv)) {
            GdkRGBA top_bg{}, bottom_bg{}, side_bg{};
            if (orion_webkit_webview_get_last_edge_backgrounds(
                    ORION_WEBKIT_WEBVIEW(wv), &top_bg, &bottom_bg, &side_bg)) {
                orion_liquid_glass_view_set_bar_background(self->main_toolbar_view, &top_bg);
                orion_liquid_glass_view_set_overscroll_edge_backgrounds(
                    self->main_toolbar_view, &top_bg, &bottom_bg, &side_bg);
                return;
            }
        }
    }
#endif
    orion_liquid_glass_view_set_bar_background(self->main_toolbar_view, nullptr);
    orion_liquid_glass_view_set_overscroll_edge_backgrounds(
        self->main_toolbar_view, nullptr, nullptr, nullptr);
}

static void
main_window_sync_borderless_state(MainWindow* self)
{
    main_window_sync_fullscreen_offload(self);

    orion::ProfileId profile_id = main_window_get_current_profile_id(self);
    orion::gtk::WeakRefWrapper self_weak(self);

    // We need to get persistent state of show_sidebar, not transient UI action state
    global_core_api->get_setting(profile_id, orion::settings::appearance::show_sidebar,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            bool show_sidebar = reply.value;

            // Sync UI action state with backend
            orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "toggle-sidebar", show_sidebar);

            gboolean always_show_toolbar_in_fullscreen
                = orion::gtk::get_boolean_action_state(G_ACTION_MAP(self), "always-show-toolbar-in-fullscreen");

            gboolean borderless = main_window_get_is_borderless(self);

            if (borderless) {
                orion::log_debug(
                    "main_window_sync_borderless_state: entering borderless mode: webkit_fullscreen=%b always_show_toolbar_in_fullscreen=%b",
                    self->webkit_fullscreen,
                    always_show_toolbar_in_fullscreen
                );
                set_top_bar_visible(self, !self->webkit_fullscreen && always_show_toolbar_in_fullscreen);
                main_window_sync_sidebar(self);
            } else {
                orion::log_debug(
                    "main_window_sync_borderless_state: leaving borderless mode: webkit_fullscreen=%b show_sidebar=%b",
                    self->webkit_fullscreen,
                    show_sidebar
                );
                if (self->webkit_fullscreen) {
                    main_window_set_is_webkit_fullscreen(self, FALSE);
                }
                self->toolbar_revealed_for_address_focus = FALSE;
                set_top_bar_visible(self, TRUE);

                if (show_sidebar) {
                    change_sidebar_visibility(self, TRUE);
                }
                main_window_sync_sidebar(self);
            }
            main_window_sync_fullscreen_offload(self);
        }
    );
}

static void
main_window_on_borderless_changed(GObject* object, GParamSpec* /*pspec*/, gpointer /*user_data*/)
{
    MainWindow* self = MAIN_WINDOW(object);
    main_window_sync_borderless_state(self);
}

//------------------------------------------------------------------------------
// Sidebar layout (TabLayout::vertical), the 0.6 design ported from orion-windows.
// CSS classes on the window drive data/themes.css:
//   .orion-sidebar-layout   the layout is active
//   .orion-sidebar-shown    the sidebar is shown inline (the page frame loses its left inset)
//   .orion-dark / .orion-hc which token values apply
//   .orion-space-N          the active space (tab group) colour that tints the window
//------------------------------------------------------------------------------

static void
set_css_class(GtkWidget* widget, const char* css_class, gboolean enabled)
{
    if (enabled) {
        gtk_widget_add_css_class(widget, css_class);
    } else {
        gtk_widget_remove_css_class(widget, css_class);
    }
}

static void
main_window_update_theme_classes(MainWindow* self)
{
    AdwStyleManager* style_manager = adw_style_manager_get_default();
    set_css_class(GTK_WIDGET(self), "orion-dark", adw_style_manager_get_dark(style_manager));
    set_css_class(GTK_WIDGET(self), "orion-hc", adw_style_manager_get_high_contrast(style_manager));
    if (GApplication* gapp = g_application_get_default(); gapp && ORION_IS_APP(gapp)) {
        orion_app_apply_theme_classes_to_window(ORION_APP(gapp), GTK_WIDGET(self));
    }
}

static void
on_style_manager_changed(AdwStyleManager* style_manager, GParamSpec* pspec, gpointer user_data)
{
    main_window_update_theme_classes(MAIN_WINDOW(user_data));
}

static void
main_window_update_space_class(MainWindow* self)
{
    for (int i = 0; i < orion::design::space_color_count; i++) {
        std::string css_class = "orion-space-" + std::to_string(i);
        gtk_widget_remove_css_class(GTK_WIDGET(self), css_class.c_str());
    }
    std::string css_class = orion::design::space_css_class(self->wrapper.window_id.value);
    gtk_widget_add_css_class(GTK_WIDGET(self), css_class.c_str());
    if (self->sidebar_glass) {
        orion_wallpaper_glass_invalidate_content_reflection(self->sidebar_glass);
    }
}

// Chrome-style vertical tabs: the address bar and Back/Forward always stay in the top header bar.
static void
main_window_update_sidebar_hosts(MainWindow* self)
{
    gboolean inline_sidebar = adw_overlay_split_view_get_show_sidebar(self->overlay_split_view)
        && !adw_overlay_split_view_get_collapsed(self->overlay_split_view);
    gboolean sidebar_shown = self->sidebar_layout && inline_sidebar;

    set_css_class(GTK_WIDGET(self), "orion-sidebar-shown", sidebar_shown);
    header_bar_set_sidebar_hosts(self->header_bar, NULL, NULL);
}

static void
on_overlay_split_view_sidebar_state_changed(AdwOverlaySplitView* split_view, GParamSpec* pspec, gpointer user_data)
{
    main_window_update_sidebar_hosts(MAIN_WINDOW(user_data));
}

static void
on_window_id_changed_update_space(MainWindow* self, GParamSpec* pspec, gpointer user_data)
{
    main_window_update_space_class(self);
}

static void
main_window_update_bookmarks_bar_visibility(MainWindow* self)
{
    // focus_mode, not ui_hidden: fullscreen auto-hide also sets ui_hidden and can leave it set after fullscreen ends
    gboolean visible = self->show_bookmarks_bar_setting && !self->sidebar_layout && !self->focus_mode;
    gtk_widget_set_visible(GTK_WIDGET(self->bookmarks_bar), visible);
}

static void
main_window_apply_tab_layout_classes(MainWindow* self, orion::settings::TabLayout layout)
{
    const gboolean is_vertical = (layout == orion::settings::TabLayout::vertical);
    const gboolean is_compact = (layout == orion::settings::TabLayout::compact);
    const gboolean is_normal = !is_vertical && !is_compact;

    set_css_class(GTK_WIDGET(self), "orion-sidebar-layout", is_vertical);
    set_css_class(GTK_WIDGET(self), "orion-compact-layout", is_compact);
    set_css_class(GTK_WIDGET(self), "orion-normal-tabs-layout", is_normal);
}

static void
main_window_apply_sidebar_layout(MainWindow* self, gboolean enabled)
{
    self->sidebar_layout = enabled;
    set_css_class(GTK_WIDGET(self), "orion-sidebar-layout", enabled);
    gtk_widget_set_overflow(
        GTK_WIDGET(self->page_content_box),
        enabled ? GTK_OVERFLOW_HIDDEN : GTK_OVERFLOW_VISIBLE
    );

    main_window_update_space_class(self);
    sidebar_set_sidebar_layout(self->sidebar, enabled);
    header_bar_set_sidebar_layout(self->header_bar, enabled);
    main_window_update_bookmarks_bar_visibility(self);

    // The Tab Groups page has no place in vertical tabs mode
    if (enabled && g_strcmp0(sidebar_get_visible_page(self->sidebar), "windows") == 0) {
        gtk_widget_activate_action(GTK_WIDGET(self), "win.sidebar-type", "s", "tabs");
    }

    gboolean is_visible = adw_overlay_split_view_get_show_sidebar(self->overlay_split_view);
    gboolean auto_show_sidebar = main_window_get_auto_show_sidebar_in_current_screen_mode(self);
    header_bar_set_sidebar_button_visible(self->header_bar, auto_show_sidebar || !is_visible);

    main_window_update_sidebar_hosts(self);
}

// One-time migrations below record that they ran only once every step succeeded: a failed step
// leaves them unmarked, so they run again at the next start. Returns the callback each step reports
// to; on_done runs once, after the last step, with whether all of them succeeded.
static std::function<void(bool ok)>
when_all_done(int steps, std::function<void(bool all_ok)> on_done)
{
    struct Progress {
        int remaining;
        bool all_ok = true;
        std::function<void(bool)> on_done;
    };
    auto progress = std::make_shared<Progress>(Progress{steps, true, std::move(on_done)});
    return [progress](bool ok) {
        progress->all_ok = progress->all_ok && ok;
        if (--progress->remaining == 0) progress->on_done(progress->all_ok);
    };
}

static void
mark_migration_done(orion::ProfileId profile_id, const auto& setting)
{
    global_core_api->set_setting(profile_id, setting, true,
        [](orion::SetSettingReply<bool> reply){ VERIFY_LOG(reply.err); });
}

// 0.6 moves every profile to the sidebar layout once, with the sidebar shown: older versions persisted
// the classic layout and a hidden sidebar, which would otherwise hide the redesign. The user's later
// choices stick; the flag keeps this from running again. Same key as orion-windows.
static void
main_window_migrate_to_sidebar_layout_once(MainWindow* self)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);

    global_core_api->get_setting(profile_id, orion::settings::appearance::sidebar_layout_migrated,
        [profile_id](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            if (reply.err || reply.value) return;

            auto step = when_all_done(2, [profile_id](bool all_ok){
                if (all_ok) mark_migration_done(profile_id, orion::settings::appearance::sidebar_layout_migrated);
            });
            // The tab_layout and show_sidebar observers apply the change to open windows
            global_core_api->set_setting(profile_id, orion::settings::tabs::tab_layout, orion::settings::TabLayout::vertical,
                [step](orion::SetSettingReply<orion::settings::TabLayout> reply){
                    if (reply.err) LOG_ERROR(reply.err);
                    step(!reply.err);
                });
            global_core_api->set_setting(profile_id, orion::settings::appearance::show_sidebar, true,
                [step](orion::SetSettingReply<bool> reply){
                    if (reply.err) LOG_ERROR(reply.err);
                    step(!reply.err);
                });
        });
}

// Seeds the default favourites into the Bookmarks Bar once per profile (new profiles get them at
// creation in profile.cpp; this covers older profiles). Sites already in the bar are skipped, and
// the seeded ones go first so they lead the favourite tiles.
static void
main_window_seed_default_favorites_once(MainWindow* self)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);
    if (main_window_get_private_mode(self) == orion::PrivateMode::yes) return;

    // Several windows of one profile start together: only one of them seeds
    static std::set<int64_t> seeding_profiles;
    if (!seeding_profiles.insert(profile_id.value).second) return;
    auto finished = [profile_id]{ seeding_profiles.erase(profile_id.value); };

    global_core_api->get_setting(profile_id, orion::settings::appearance::default_favorites_seeded,
        [profile_id, finished](orion::GetSettingReply<bool> reply){
            if (reply.err) LOG_ERROR(reply.err);
            if (reply.err) {
                finished();
                return;
            }
            const bool already_seeded = reply.value;

            orion::favorites::load(profile_id,
                [profile_id, already_seeded, finished](orion::BookmarkFolderId bar_id, std::vector<orion::BookmarkDto> bookmarks){
                    if (bar_id == orion::BookmarkFolderId(0)) { // no bar, or it could not be read
                        finished();
                        return;
                    }

                    // Migrate the legacy seeded "Orion for Linux" bookmark to "Cirrus" in-place
                    // so existing profiles stop surfacing stale branding in omnibox suggestions.
                    for (const orion::BookmarkDto& b : bookmarks) {
                        if (b.name == "Orion for Linux" &&
                            (b.address == "https://github.com/DoublOne-Studios/orion-linux" ||
                             b.address == "https://github.com/DoublOne-Studios/orion-linux/")) {
                            orion::UpdateBookmarkQuery upd{};
                            upd.id = b.id;
                            upd.name = "Cirrus";
                            upd.address = "https://github.com/DjDeveloperr/Cirrus";
                            upd.update_name = true;
                            upd.update_address = true;
                            global_core_api->update_bookmark(std::move(upd), [](orion::Error err){
                                if (err) LOG_ERROR(err);
                            });
                        }
                    }

                    if (already_seeded) {
                        finished();
                        return;
                    }

                    std::set<std::string> existing_hosts;
                    double min_seq = 1.0;
                    for (const orion::BookmarkDto& b : bookmarks) {
                        existing_hosts.insert(orion::design::host_of(b.address) + "|" + b.address);
                        existing_hosts.insert(orion::design::host_of(b.address));
                        min_seq = std::min(min_seq, b.seq_num);
                    }

                    // Place before existing items, keeping the list order. The last
                    // default must land below min_seq, not on it, or it ties with the
                    // current first bookmark.
                    double seq = min_seq - static_cast<double>(orion::default_favorites.size()) - 1.0;
                    std::vector<orion::CreateBookmarkQuery> creates;
                    for (const orion::DefaultFavorite& fav : orion::default_favorites) {
                        std::string host = orion::design::host_of(fav.url);
                        // github.com is shared by many repos: only skip on an exact URL match
                        bool is_github = host == "github.com";
                        bool present = is_github
                            ? existing_hosts.count(host + "|" + fav.url) > 0
                            : existing_hosts.count(host) > 0;
                        seq += 1.0;
                        if (present) continue;

                        orion::CreateBookmarkQuery create{};
                        create.profile_id = profile_id;
                        create.name = fav.title;
                        create.address = fav.url;
                        create.parent_folder_id = bar_id;
                        // Empty bar: append in order; otherwise place before existing items
                        if (!bookmarks.empty()) {
                            create.seq_num = seq;
                        }
                        creates.push_back(std::move(create));
                    }

                    auto done = [profile_id, finished](bool all_ok){
                        if (all_ok) mark_migration_done(profile_id, orion::settings::appearance::default_favorites_seeded);
                        finished();
                    };
                    if (creates.empty()) {
                        done(true);
                        return;
                    }
                    auto step = when_all_done(static_cast<int>(creates.size()), done);
                    for (orion::CreateBookmarkQuery& create : creates) {
                        global_core_api->create_bookmark(std::move(create), [step](orion::CreateBookmarkReply r){
                            if (r.err) LOG_ERROR(r.err);
                            step(!r.err);
                        });
                    }
                });
        });
}

// 0.6 also slims the default toolbar (Standard layout). Profiles store their toolbar items, so existing
// profiles are reset to the new defaults once; customising the toolbar afterwards sticks. Each layout
// records its own completion, so retrying one never resets the other again.
static void
reset_toolbar_layout_once(orion::ProfileId profile_id, bool is_compact_tab_layout, auto done_setting)
{
    global_core_api->get_setting(profile_id, done_setting,
        [profile_id, is_compact_tab_layout, done_setting](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            if (reply.value) return;

            std::function<void(bool)> step = [profile_id, done_setting](bool ok){
                if (ok) mark_migration_done(profile_id, done_setting);
            };
            orion::GetToolbarItemsQuery get_query{};
            get_query.profile_id = profile_id;
            get_query.is_compact_tab_layout = is_compact_tab_layout;
            global_core_api->get_toolbar_items(get_query,
                [profile_id, is_compact_tab_layout, step](orion::GetToolbarItemsReply items_reply){
                    if (items_reply.err) {
                        LOG_ERROR(items_reply.err);
                        step(false);
                        return;
                    }
                    auto reset = [profile_id, is_compact_tab_layout, step]{
                        orion::ResetToolbarItemsQuery query{
                            .profile_id = profile_id,
                            .is_compact_tab_layout = is_compact_tab_layout,
                            .in_toolbar = true,
                            .in_overflow_menu = true,
                        };
                        global_core_api->reset_toolbar_items(query, [step](orion::Error err){
                            if (err) LOG_ERROR(err);
                            step(!err);
                        });
                    };

                    std::vector<orion::ProgrammableButtonId> button_ids;
                    for (const orion::ToolbarItemDto& item : items_reply.items) {
                        if (item.item_type == orion::ToolbarItemType::programmable_button) {
                            button_ids.push_back(orion::PROGRAMMABLE_BUTTON_ID(item.id));
                        }
                    }
                    if (button_ids.empty()) {
                        reset();
                        return;
                    }

                    // A reset deletes programmable buttons with their actions and shortcuts. Every default
                    // overflow menu has an unset placeholder button, so only a button someone set up
                    // (an action or a shortcut) keeps this toolbar as it is.
                    orion::GetProgrammableButtonsQuery buttons_query{};
                    buttons_query.profile_id = profile_id;
                    buttons_query.ids = std::move(button_ids);
                    global_core_api->get_programmable_buttons(buttons_query,
                        [reset, step](orion::GetProgrammableButtonsReply buttons_reply){
                            if (buttons_reply.err) {
                                LOG_ERROR(buttons_reply.err);
                                step(false);
                                return;
                            }
                            bool configured = std::any_of(buttons_reply.items.begin(), buttons_reply.items.end(),
                                [](const orion::ProgrammableButtonDto& button){
                                    return button.action_type != orion::ProgrammableButtonActionType::not_set ||
                                        !button.keyboard_shortcut.empty();
                                });
                            if (configured) {
                                step(true);
                            } else {
                                reset();
                            }
                        });
                });
        });
}

static void
main_window_reset_toolbar_to_new_defaults_once(MainWindow* self)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);
    reset_toolbar_layout_once(profile_id, false, orion::settings::appearance::toolbar_declutter_migrated);
    reset_toolbar_layout_once(profile_id, true, orion::settings::appearance::toolbar_declutter_migrated_compact);
    reset_toolbar_layout_once(profile_id, true, orion::settings::appearance::toolbar_compact_v2_migrated);
}

static void
main_window_setup_settings(MainWindow* self)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);
    orion::WindowId window_id = self->wrapper.window_id;
    orion::gtk::WeakRefWrapper self_weak(self);

    main_window_migrate_to_sidebar_layout_once(self);
    main_window_reset_toolbar_to_new_defaults_once(self);
    main_window_seed_default_favorites_once(self);

    global_core_api->get_setting(profile_id, orion::settings::tabs::tab_layout,
        [self_weak,profile_id](orion::GetSettingReply<orion::settings::TabLayout> reply){
            VERIFY_LOG(reply.err);
            orion::settings::TabLayout tab_layout = reply.value;

            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            if(tab_layout == orion::settings::TabLayout::vertical)
            {
                // Show sidebar in vertical tab layout but only if persisted show_sidebar state is true
                main_window_set_show_sidebar_setting(self, TRUE);
            }
            gtk_widget_set_visible(GTK_WIDGET(self->tab_bar), tab_layout == orion::settings::TabLayout::standard);
            main_window_apply_tab_layout_classes(self, tab_layout);
            main_window_apply_sidebar_layout(self, tab_layout == orion::settings::TabLayout::vertical);
            self->initial_tab_layout_loaded = TRUE;
            main_window_maybe_finish_initial_sidebar_sync(self);

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "tab-layout-setting");
            std::string target;
            switch(tab_layout)
            {
                case orion::settings::TabLayout::standard:
                    target = "standard";
                    break;
                case orion::settings::TabLayout::compact:
                    target = "compact";
                    break;
                case orion::settings::TabLayout::vertical:
                    target = "vertical";
                    break;
                default:
                    target = "standard";
                    break;
            }
            g_action_change_state(action, g_variant_new_string(target.c_str()));
        }
    );

    self->wrapper.tab_layout_setting_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::tab_layout,
        [self_weak,profile_id](orion::SingleSettingChange<orion::settings::TabLayout> change){
            if(change.profile_id!=profile_id) return;
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            main_window_setup_main_menu_button(self);
            
            if(change.new_value == orion::settings::TabLayout::vertical)
            {
                gtk_widget_activate_action(GTK_WIDGET(self), "win.sidebar-type", "s", "tabs");
                main_window_set_show_sidebar_setting(self, TRUE);
            }
            else
            {
                if(strcmp(sidebar_get_visible_page(self->sidebar), "tabs")==0)
                {
                    main_window_set_show_sidebar_setting(self, FALSE);
                }
            }
            gtk_widget_set_visible(GTK_WIDGET(self->tab_bar), change.new_value == orion::settings::TabLayout::standard);
            main_window_apply_tab_layout_classes(self, change.new_value);
            main_window_apply_sidebar_layout(self, change.new_value == orion::settings::TabLayout::vertical);
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "tab-layout-setting");
            std::string target;
            switch(change.new_value)
            {
                case orion::settings::TabLayout::standard:
                    target = "standard";
                    break;
                case orion::settings::TabLayout::compact:
                    target = "compact";
                    break;
                case orion::settings::TabLayout::vertical:
                    target = "vertical";
                    break;
                default:
                    target = "standard";
                    break;
            }
            g_action_change_state(action, g_variant_new_string(target.c_str()));
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::show_bookmarks_bar,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            self->show_bookmarks_bar_setting = reply.value;
            main_window_update_bookmarks_bar_visibility(self);
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "bookmarks-bar-visibility");
            g_action_change_state(action, g_variant_new_boolean(reply.value));
        }
    );

    self->wrapper.bookmarks_bar_visibility_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::show_bookmarks_bar,
        [self_weak,profile_id](orion::SingleSettingChange<bool> change){
            if(change.profile_id!=profile_id) return;
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            self->show_bookmarks_bar_setting = change.new_value;
            main_window_update_bookmarks_bar_visibility(self);
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "bookmarks-bar-visibility");
            g_action_change_state(action, g_variant_new_boolean(change.new_value));
        }
    );

    auto focus_mode_handler = [self_weak,profile_id](bool enabled){
        global_core_api->get_setting(profile_id, orion::settings::appearance::show_bookmarks_bar,
            [=](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);
                bool show_bookmarks_bar = reply.value;

                global_core_api->get_setting(profile_id, orion::settings::tabs::tab_layout,
                    [=](orion::GetSettingReply<orion::settings::TabLayout> reply){
                        VERIFY_LOG(reply.err);
                        bool use_standard_tabs = reply.value == orion::settings::TabLayout::standard;
                        bool use_compact_tabs = reply.value == orion::settings::TabLayout::compact;

                        global_core_api->get_setting(profile_id, orion::settings::appearance::show_sidebar,
                            [=](orion::GetSettingReply<bool> reply){
                                VERIFY_LOG(reply.err);
                                bool show_sidebar = reply.value;

                                auto self_strong = self_weak.lock();
                                if (!self_strong) return;
                                MainWindow* self = MAIN_WINDOW(self_strong.get());

                                GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "toggle-focus-mode");
                                g_action_change_state(action, g_variant_new_boolean(enabled));
                                TabBar* compact_tab_bar = header_bar_get_compact_page_content_tabbar(self->header_bar);

                                if (enabled) {
                                    gtk_widget_add_css_class(GTK_WIDGET(self), "focus-mode-enabled");
                                    gtk_widget_set_visible(GTK_WIDGET(self->bookmarks_bar), FALSE);
                                    gtk_widget_set_visible(GTK_WIDGET(self->tab_bar), FALSE);
                                    gtk_widget_set_visible(GTK_WIDGET(compact_tab_bar), FALSE);

                                    change_sidebar_visibility(self, FALSE);
                                    orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "toggle-sidebar", FALSE);
                                    
                                    // This causes the overlay to be drawn over the web page content
                                    gtk_overlay_set_measure_overlay(self->top_bar_overlay,
                                        GTK_WIDGET(self->main_ui_revealer), FALSE
                                    );

                                    set_top_bar_visible(self, FALSE);
                                    self->ui_hidden = TRUE;
                                    self->focus_mode = TRUE;
                                } else {
                                    gtk_widget_remove_css_class(GTK_WIDGET(self), "focus-mode-enabled");
                                    self->show_bookmarks_bar_setting = show_bookmarks_bar;
                                    gtk_widget_set_visible(GTK_WIDGET(self->bookmarks_bar), show_bookmarks_bar && !self->sidebar_layout);
                                    gtk_widget_set_visible(GTK_WIDGET(self->tab_bar), use_standard_tabs);
                                    gtk_widget_set_visible(GTK_WIDGET(compact_tab_bar), use_compact_tabs);

                                    if (show_sidebar) {
                                        orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "toggle-sidebar", TRUE);
                                        main_window_sync_sidebar(self);
                                    }

                                    // This causes the overlay to be drawn above the web page content
                                    gtk_overlay_set_measure_overlay(self->top_bar_overlay,
                                        GTK_WIDGET(self->main_ui_revealer), TRUE
                                    );
                                    
                                    self->toolbar_revealed_for_address_focus = FALSE;
                                    set_top_bar_visible(self, TRUE);
                                    self->ui_hidden = FALSE;
                                    self->focus_mode = FALSE;
                                }
                            }
                        );
                    }
                );
            }
        );
    };

    global_core_api->get_windows({window_id}, [focus_mode_handler](orion::GetWindowsReply reply){
        VERIFY_LOG(reply.err);
        if (reply.windows.empty()) {
            orion::log_error("main_window_setup_settings: window id does not exist");
            return;
        }
        bool is_focus_mode = reply.windows.at(0).is_focus_mode;
        focus_mode_handler(is_focus_mode);
    });

    self->wrapper.focus_mode_observer = global_core_api->windows_change().add_observer(
        [focus_mode_handler,window_id](const orion::WindowsChange& change){
            for (const auto& updated_window : change.updated) {
                if (updated_window.id == window_id && change.updated_is_focus_mode) {
                    focus_mode_handler(updated_window.is_focus_mode);
                }
            }
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::bookmarks_bar_style,
        [self_weak](orion::GetSettingReply<orion::settings::BookmarksBarStyle> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "bookmarks-bar-style");
            g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i",int32_t(reply.value))));
        }
    );

    self->wrapper.bookmarks_bar_style_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::bookmarks_bar_style,
        [self_weak, profile_id](orion::SingleSettingChange<orion::settings::BookmarksBarStyle> change){
            if(change.profile_id!=profile_id) return;
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "bookmarks-bar-style");
            g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i",int32_t(change.new_value))));
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::toolbar_item_style,
        [self_weak](orion::GetSettingReply<orion::settings::ToolbarItemStyle> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "toolbar-item-style");
            g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i",int32_t(reply.value))));
        }
    );

    self->wrapper.toolbar_item_style_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::toolbar_item_style,
        [self_weak, profile_id](orion::SingleSettingChange<orion::settings::ToolbarItemStyle> change){
            if(change.profile_id!=profile_id) return;
            auto self_strong = self_weak.lock();
            if(!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "toolbar-item-style");
            g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i",int32_t(change.new_value))));
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::profiles_button_style,
        [self_weak](orion::GetSettingReply<orion::settings::ProfilesButtonStyle> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "profiles-button-style");
            g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i", int32_t(reply.value))));
        }
    );

    self->wrapper.profiles_button_style_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::profiles_button_style,
        [self_weak,profile_id](orion::SingleSettingChange<orion::settings::ProfilesButtonStyle> change){
            if (change.profile_id != profile_id) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "profiles-button-style");
            g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i", int32_t(change.new_value))));

            refresh_profile_icon_label(self);
        }
    );
        
    global_core_api->get_setting(profile_id, orion::settings::tabs::show_tab_preview_on_hover,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "show-tab-preview-on-hover");
            g_action_change_state(action, g_variant_new_boolean(reply.value));
        }
    );

    self->wrapper.show_tab_preview_on_hover_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::show_tab_preview_on_hover,
        [self_weak,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "show-tab-preview-on-hover");
            g_action_change_state(action, g_variant_new_boolean(change.new_value));

            refresh_profile_icon_label(self);
        }
    );

    auto show_recently_opened_on_top_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "show-recently-opened-on-top");
        g_action_change_state(action, g_variant_new_boolean(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::windows::show_recently_opened_on_top,
        [show_recently_opened_on_top_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            show_recently_opened_on_top_handler(reply.value);
        }
    );

    self->wrapper.show_recently_opened_on_top_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::windows::show_recently_opened_on_top,
        [show_recently_opened_on_top_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            show_recently_opened_on_top_handler(change.new_value);
        }
    );

    auto switch_saved_windows_in_place_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "switch-saved-windows-in-place");
        g_action_change_state(action, g_variant_new_boolean(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::windows::switch_saved_windows_in_place,
        [switch_saved_windows_in_place_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            switch_saved_windows_in_place_handler(reply.value);
        }
    );

    self->wrapper.switch_saved_windows_in_place_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::windows::switch_saved_windows_in_place,
        [switch_saved_windows_in_place_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            switch_saved_windows_in_place_handler(change.new_value);
        }
    );

    auto show_tab_switcher_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "show-tab-switcher");
        g_action_change_state(action, g_variant_new_boolean(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::tabs::use_tab_switcher_ui_for_ctrl_tab,
        [show_tab_switcher_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            show_tab_switcher_handler(reply.value);
        }
    );

    self->wrapper.use_tab_switcher_ui_for_ctrl_tab_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::use_tab_switcher_ui_for_ctrl_tab,
        [show_tab_switcher_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            show_tab_switcher_handler(change.new_value);
        }
    );
        
    auto open_new_tab_next_to_current_tab_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        //orion::log_debug("%s", std::format("obtained open_new_tab_next_to_current_tab setting value: {}", new_value).c_str());
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "open-new-tab-next-to-current-tab");
        g_action_change_state(action, g_variant_new_boolean(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::tabs::open_new_tab_next_to_current_tab,
        [open_new_tab_next_to_current_tab_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            open_new_tab_next_to_current_tab_handler(reply.value);
        }
    );

    self->wrapper.open_new_tab_next_to_current_tab_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::open_new_tab_next_to_current_tab,
        [open_new_tab_next_to_current_tab_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            open_new_tab_next_to_current_tab_handler(change.new_value);
        }
    );

    auto tab_switch_order_handler = [self_weak](orion::settings::TabSwitchOrder reply){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "tab-switch-order");
        g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i",int32_t(reply))));
    };

    global_core_api->get_setting(profile_id, orion::settings::tabs::tab_switch_order,
        [tab_switch_order_handler](orion::GetSettingReply<orion::settings::TabSwitchOrder> reply){
            VERIFY_LOG(reply.err);
            tab_switch_order_handler(reply.value);
        }
    );
        
    auto show_favicons_inside_tabs_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "show-favicons-inside-tabs");
        orion::log_verbose("show_favicons_inside_tabs: new_value=%d", (int)new_value); 
        g_action_change_state(action, g_variant_new_boolean(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::tabs::show_favicons_inside_tabs,
        [show_favicons_inside_tabs_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            show_favicons_inside_tabs_handler(reply.value);
        }
    );

    self->wrapper.show_favicons_inside_tabs_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::show_favicons_inside_tabs,
        [show_favicons_inside_tabs_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            show_favicons_inside_tabs_handler(change.new_value);
        }
    );

    auto always_show_website_titles_in_tabs_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "always-show-website-titles-in-tabs");
        orion::log_verbose("always_show_website_titles_in_tabs: new_value=%d", (int)new_value); 
        g_action_change_state(action, g_variant_new_boolean(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::tabs::always_show_website_titles_in_tabs,
        [always_show_website_titles_in_tabs_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            always_show_website_titles_in_tabs_handler(reply.value);
        }
    );

    self->wrapper.always_show_website_titles_in_tabs_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::always_show_website_titles_in_tabs,
        [always_show_website_titles_in_tabs_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            always_show_website_titles_in_tabs_handler(change.new_value);
        }
    );
    
    auto file_download_location_handler = [self_weak](orion::settings::FileDownloadLocation new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "file-download-location");
        orion::log_verbose("file_download_location: new_value=%d", (int)new_value); 
        g_action_change_state(action, g_variant_new_take_string(g_strdup_printf("%i",int32_t(new_value))));
    };

    global_core_api->get_setting(profile_id, orion::settings::general::file_download_location,
        [self_weak,file_download_location_handler](orion::GetSettingReply<orion::settings::FileDownloadLocation> reply){
            VERIFY_LOG(reply.err);
            file_download_location_handler(reply.value);
        }
    );

    self->wrapper.file_download_location_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::general::file_download_location,
        [file_download_location_handler,profile_id]
        (orion::SingleSettingChange<orion::settings::FileDownloadLocation> change){
            if (change.profile_id != profile_id) return;
            file_download_location_handler(change.new_value);
        }
    );

    auto file_download_custom_path_handler = [self_weak](std::string new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "file-download-custom-path");
        orion::log_verbose("file_download_custom_path: new_value=%s", new_value.c_str()); 
        g_action_change_state(action, g_variant_new_string(new_value.c_str()));
    };

    global_core_api->get_setting(profile_id, orion::settings::general::file_download_custom_path,
        [file_download_custom_path_handler](orion::GetSettingReply<std::string> reply){
            VERIFY_LOG(reply.err);
            file_download_custom_path_handler(reply.value);
        }
    );

    self->wrapper.file_download_custom_path_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::general::file_download_custom_path,
        [file_download_custom_path_handler,profile_id](orion::SingleSettingChange<std::string> change){
            if (change.profile_id != profile_id) return;
            file_download_custom_path_handler(change.new_value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::show_sidebar,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "toggle-sidebar", reply.value);
            main_window_sync_sidebar(self);
            self->initial_show_sidebar_loaded = TRUE;
            main_window_maybe_finish_initial_sidebar_sync(self);
        }
    );

    self->wrapper.show_sidebar_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::show_sidebar,
        [profile_id,self_weak](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "toggle-sidebar", change.new_value);
            main_window_sync_sidebar(self);
        }
    );

    auto auto_show_sidebar_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "auto-show-sidebar", new_value);
        
        main_window_sync_sidebar(self);
    };

    global_core_api->get_setting(profile_id, orion::settings::appearance::auto_show_sidebar,
        [auto_show_sidebar_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto_show_sidebar_handler(reply.value);
        }
    );

    self->wrapper.auto_show_sidebar_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::auto_show_sidebar,
        [auto_show_sidebar_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            auto_show_sidebar_handler(change.new_value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::auto_show_sidebar_in_fullscreen,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "auto-show-sidebar-in-fullscreen");
            g_action_change_state(action, g_variant_new_boolean(reply.value));
        }
    );

    self->wrapper.auto_show_sidebar_in_fullscreen_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::auto_show_sidebar_in_fullscreen,
        [self_weak,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "auto-show-sidebar-in-fullscreen");
            g_action_change_state(action, g_variant_new_boolean(change.new_value));
            
            // Never show top bar if in webkit fullscreen
            if (!self->webkit_fullscreen && main_window_get_is_borderless(self)) {
                change_sidebar_visibility(self, change.new_value);
            }
        }
    );

    auto apply_sidebar_material = [self_weak](orion::settings::SidebarMaterial mat) {
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        if (!self->sidebar_glass) return;
        OrionSidebarMaterial mode = ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS;
        switch (mat) {
            case orion::settings::SidebarMaterial::content_glass:
                mode = ORION_SIDEBAR_MATERIAL_CONTENT_GLASS;
                break;
            case orion::settings::SidebarMaterial::solid:
                mode = ORION_SIDEBAR_MATERIAL_SOLID;
                break;
            case orion::settings::SidebarMaterial::desktop_glass:
            case orion::settings::SidebarMaterial::not_set:
            default:
                mode = ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS;
                break;
        }
        orion_wallpaper_glass_set_material(self->sidebar_glass, mode);
        set_css_class(GTK_WIDGET(self), "orion-sidebar-solid", mode == ORION_SIDEBAR_MATERIAL_SOLID);
        set_css_class(GTK_WIDGET(self), "orion-sidebar-content-glass", mode == ORION_SIDEBAR_MATERIAL_CONTENT_GLASS);
    };

    global_core_api->get_setting(profile_id, orion::settings::appearance::sidebar_material,
        [apply_sidebar_material](orion::GetSettingReply<orion::settings::SidebarMaterial> reply){
            VERIFY_LOG(reply.err);
            apply_sidebar_material(reply.value);
        }
    );

    self->wrapper.sidebar_material_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::sidebar_material,
        [apply_sidebar_material, profile_id](orion::SingleSettingChange<orion::settings::SidebarMaterial> change){
            if (change.profile_id != profile_id) return;
            apply_sidebar_material(change.new_value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::always_show_toolbar_in_fullscreen,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "always-show-toolbar-in-fullscreen");
            g_action_change_state(action, g_variant_new_boolean(reply.value));
        }
    );

    self->wrapper.always_show_toolbar_in_fullscreen_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::always_show_toolbar_in_fullscreen,
        [self_weak,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "always-show-toolbar-in-fullscreen");
            g_action_change_state(action, g_variant_new_boolean(change.new_value));
            
            // Never show top bar if in webkit fullscreen
            if (!self->webkit_fullscreen && main_window_get_is_borderless(self)) {
                set_top_bar_visible(self, change.new_value);
            }
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::show_status_bar_on_link_hover,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "toggle-show-status-bar-on-link-hover");
            g_action_change_state(action, g_variant_new_boolean(reply.value));
        }
    );

    self->wrapper.show_status_bar_on_link_hover_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::show_status_bar_on_link_hover,
        [self_weak,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "toggle-show-status-bar-on-link-hover");
            g_action_change_state(action, g_variant_new_boolean(change.new_value));
        }
    );

    auto window_list_button_style_handler = [self_weak](orion::settings::WindowListButtonStyle new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_string_action_state(G_ACTION_MAP(self), "window-list-button-style",
            std::to_string(orion::enums::to_underlying(new_value)).c_str());
    };

    global_core_api->get_setting(profile_id, orion::settings::appearance::window_list_button_style,
        [window_list_button_style_handler](orion::GetSettingReply<orion::settings::WindowListButtonStyle> reply){
            VERIFY_LOG(reply.err);
            window_list_button_style_handler(reply.value);
        }
    );

    self->wrapper.window_list_button_style_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::appearance::window_list_button_style,
        [window_list_button_style_handler,profile_id](orion::SingleSettingChange<orion::settings::WindowListButtonStyle> change){
            if (change.profile_id != profile_id) return;
            window_list_button_style_handler(change.new_value);
        }
    );

    auto when_opening_link_in_new_tab_make_it_active_handler = [self_weak](bool new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "when-opening-link-in-new-tab-make-it-active", new_value);
    };

    global_core_api->get_setting(profile_id, orion::settings::tabs::when_opening_link_in_new_tab_make_it_active,
        [when_opening_link_in_new_tab_make_it_active_handler](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            when_opening_link_in_new_tab_make_it_active_handler(reply.value);
        }
    );

    self->wrapper.when_opening_link_in_new_tab_make_it_active_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::tabs::when_opening_link_in_new_tab_make_it_active,
        [when_opening_link_in_new_tab_make_it_active_handler,profile_id](orion::SingleSettingChange<bool> change){
            if (change.profile_id != profile_id) return;
            when_opening_link_in_new_tab_make_it_active_handler(change.new_value);
        }
    );
    
    auto reader_mode_font_size_index_handler = [self_weak](int64_t new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_int64_action_state(G_ACTION_MAP(self), "reader-mode-font-size-index", new_value);
    };

    global_core_api->get_setting(profile_id, orion::settings::reader_mode::font_size_index,
        [reader_mode_font_size_index_handler](orion::GetSettingReply<int64_t> reply){
            VERIFY_LOG(reply.err);
            reader_mode_font_size_index_handler(reply.value);
        }
    );

    self->wrapper.reader_mode_font_size_index_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::reader_mode::font_size_index,
        [reader_mode_font_size_index_handler,profile_id](orion::SingleSettingChange<int64_t> change){
            if (change.profile_id != profile_id) return;
            reader_mode_font_size_index_handler(change.new_value);
        }
    );
    
    auto reader_mode_background_type_handler = [self_weak](orion::settings::ReaderModeBackgroundType new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_enum_action_state<orion::settings::ReaderModeBackgroundType>(G_ACTION_MAP(self), "reader-mode-background-type", new_value);
    };

    global_core_api->get_setting(profile_id, orion::settings::reader_mode::background_type,
        [reader_mode_background_type_handler](orion::GetSettingReply<orion::settings::ReaderModeBackgroundType> reply){
            VERIFY_LOG(reply.err);
            reader_mode_background_type_handler(reply.value);
        }
    );

    self->wrapper.reader_mode_background_type_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::reader_mode::background_type,
        [reader_mode_background_type_handler,profile_id](orion::SingleSettingChange<orion::settings::ReaderModeBackgroundType> change){
            if (change.profile_id != profile_id) return;
            reader_mode_background_type_handler(change.new_value);
        }
    );
    
    auto reader_mode_font_name_handler = [self_weak](orion::settings::Font new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_int64_action_state(G_ACTION_MAP(self), "reader-mode-font-name", int64_t(new_value));
    };

    global_core_api->get_setting(profile_id, orion::settings::reader_mode::font_name,
        [reader_mode_font_name_handler](orion::GetSettingReply<orion::settings::Font> reply){
            VERIFY_LOG(reply.err);
            reader_mode_font_name_handler(reply.value);
        }
    );

    self->wrapper.reader_mode_font_name_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::reader_mode::font_name,
        [reader_mode_font_name_handler,profile_id](orion::SingleSettingChange<orion::settings::Font> change){
            if (change.profile_id != profile_id) return;
            reader_mode_font_name_handler(change.new_value);
        }
    );
    
    auto reader_mode_document_width_handler = [self_weak](int64_t new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_int64_action_state(G_ACTION_MAP(self), "reader-mode-document-width", new_value);
    };

    global_core_api->get_setting(profile_id, orion::settings::reader_mode::document_width,
        [reader_mode_document_width_handler](orion::GetSettingReply<int64_t> reply){
            VERIFY_LOG(reply.err);
            reader_mode_document_width_handler(reply.value);
        }
    );

    self->wrapper.reader_mode_document_width_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::reader_mode::document_width,
        [reader_mode_document_width_handler,profile_id](orion::SingleSettingChange<int64_t> change){
            if (change.profile_id != profile_id) return;
            reader_mode_document_width_handler(change.new_value);
        }
    );
    
    auto reader_mode_text_alignment_handler = [self_weak](orion::settings::TextAlignment new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_enum_action_state<orion::settings::TextAlignment>(G_ACTION_MAP(self), "reader-mode-text-alignment", new_value);
    };

    global_core_api->get_setting(profile_id, orion::settings::reader_mode::text_alignment,
        [reader_mode_text_alignment_handler](orion::GetSettingReply<orion::settings::TextAlignment> reply){
            VERIFY_LOG(reply.err);
            reader_mode_text_alignment_handler(reply.value);
        }
    );

    self->wrapper.reader_mode_text_alignment_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::reader_mode::text_alignment,
        [reader_mode_text_alignment_handler,profile_id](orion::SingleSettingChange<orion::settings::TextAlignment> change){
            if (change.profile_id != profile_id) return;
            reader_mode_text_alignment_handler(change.new_value);
        }
    );
    
    auto reader_mode_border_shadow_enabled_handler = [self_weak](orion::settings::ReaderModeBorderShadowEnabled new_value){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        
        orion::gtk::set_enum_action_state<orion::settings::ReaderModeBorderShadowEnabled>(G_ACTION_MAP(self), "reader-mode-border-shadow-enabled", new_value);
    };

    global_core_api->get_setting(profile_id, orion::settings::reader_mode::border_shadow_enabled,
        [reader_mode_border_shadow_enabled_handler](orion::GetSettingReply<orion::settings::ReaderModeBorderShadowEnabled> reply){
            VERIFY_LOG(reply.err);
            reader_mode_border_shadow_enabled_handler(reply.value);
        }
    );

    self->wrapper.reader_mode_border_shadow_enabled_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::reader_mode::border_shadow_enabled,
        [reader_mode_border_shadow_enabled_handler,profile_id](orion::SingleSettingChange<orion::settings::ReaderModeBorderShadowEnabled> change){
            if (change.profile_id != profile_id) return;
            reader_mode_border_shadow_enabled_handler(change.new_value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::general::low_power_mode,
    [self_weak](orion::GetSettingReply<bool> reply){
        VERIFY_LOG(reply.err);
        
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());

        orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "low-power-mode", reply.value);
        cirrus::power::set_low_power_mode(reply.value);

        if (reply.value && self->wrapper.tab_view_map) {
            for (const auto& [_, tab_view] : *self->wrapper.tab_view_map) {
                if (tab_view) {
                    orion_webview_tab_view_sleep_inactive_tabs(tab_view);
                }
            }
        }
    });

    self->wrapper.low_power_mode_setting_observer = global_core_api->add_single_setting_change_observer(
        orion::settings::general::low_power_mode,
    [profile_id,self_weak](orion::SingleSettingChange<bool> change){
        if (change.profile_id != profile_id) return;

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());

        orion::log_debug(
            "main_window_constructed: low_power_mode changed: %d->%d",
            change.old_value, change.new_value
        );
        orion::gtk::set_boolean_action_state(G_ACTION_MAP(self), "low-power-mode", change.new_value);
        cirrus::power::set_low_power_mode(change.new_value);

        if (change.new_value && self->wrapper.tab_view_map) {
            for (const auto& [_, tab_view] : *self->wrapper.tab_view_map) {
                if (tab_view) {
                    orion_webview_tab_view_sleep_inactive_tabs(tab_view);
                }
            }
        }
    });
}

static void
main_window_unrealize(GtkWidget* widget, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(widget);

    global_core_api->single_setting_change().clear_observer(&self->wrapper.tab_layout_setting_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.bookmarks_bar_visibility_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.bookmarks_bar_style_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.toolbar_item_style_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.window_list_button_style_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.profiles_button_style_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.show_tab_preview_on_hover_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.show_recently_opened_on_top_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.switch_saved_windows_in_place_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.use_tab_switcher_ui_for_ctrl_tab_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.tab_switch_order_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.show_favicons_inside_tabs_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.always_show_website_titles_in_tabs_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.open_new_tab_next_to_current_tab_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.file_download_location_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.file_download_custom_path_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.show_sidebar_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.auto_show_sidebar_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.auto_show_sidebar_in_fullscreen_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.sidebar_material_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.always_show_toolbar_in_fullscreen_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.show_status_bar_on_link_hover_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.when_opening_link_in_new_tab_make_it_active_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.reader_mode_font_size_index_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.reader_mode_background_type_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.reader_mode_font_name_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.reader_mode_document_width_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.reader_mode_text_alignment_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.reader_mode_border_shadow_enabled_observer);
    global_core_api->single_setting_change().clear_observer(&self->wrapper.low_power_mode_setting_observer);
    if(self->wrapper.page_tweaks_observer != orion::ObserverId(0))
    {
        global_core_api->settings_change().clear_observer(&self->wrapper.page_tweaks_observer);
    }
    
    global_core_api->bookmarks_change().clear_observer(&self->wrapper.recently_bookmarked_change_observer);
    global_core_api->bookmarks_change().clear_observer(&self->wrapper.all_bookmarked_change_observer);
    global_core_api->bookmark_folders_change().clear_observer(&self->wrapper.all_folders_change_observer);
    global_core_api->recently_closed_tabs_change().clear_observer(&self->wrapper.recently_closed_tabs_observer);
    global_core_api->windows_change().clear_observer(&self->wrapper.focus_mode_observer);
    global_core_api->programmable_buttons_change().clear_observer(&self->wrapper.programmable_buttons_observer);
}

// Note: Be careful, realize() can be called multiple times during the lifetime of the same GtkWidget
static void
main_window_realize(GtkWidget* widget, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(widget);
    main_window_setup_settings(self);
    main_window_setup_main_menu_button(self);
}

static void
on_show(GtkWidget* win, gpointer user_data)
{
}

static void
on_window_id_notify(MainWindow* win, GParamSpec* pspec, gpointer user_data)
{
    // update the backend with the new window ID
    orion::WindowId window_id = win->wrapper.window_id;
    orion::UiWindowId ui_window_id = static_cast<orion::UiWindowId>(win);
    global_core_api->set_window_id_for_ui_window(ui_window_id, window_id);
    // leave the owner window ID as is
}

static void
on_profile_id_notify(MainWindow* win, GParamSpec* pspec, gpointer user_data)
{
    orion::ProfileId old_id =
        main_window_get_current_webview_factory(win).profile_id();
    orion::ProfileId new_id = win->wrapper.profile_id;

    if (old_id != new_id) {
        // Legacy: This should never happen anymore - profile id of a main window can never change
        // during the lifetime of the window
        orion::log_warning(
            "main_window: on_profile_id_notify: suspicious profile id change %lld->%lld in main window %lld",
            old_id, new_id, win->wrapper.window_id);
        
        return;
    }

    refresh_profile_icon_label(win);

    if(gtk_widget_get_visible(GTK_WIDGET(win->bookmarks_bar)))
    {
        gtk_widget_set_visible(GTK_WIDGET(win->bookmarks_bar), false);
        gtk_widget_set_visible(GTK_WIDGET(win->bookmarks_bar), true);
    }
}

static void
main_window_force_close_all_dialogs(MainWindow* self)
{
    GListModel* dialogs = adw_application_window_get_dialogs(ADW_APPLICATION_WINDOW(self));
    defer([dialogs](){ g_object_unref(dialogs); });

    guint n = g_list_model_get_n_items(dialogs);

    for (guint i = 0; i < n; i++) {
        AdwDialog* dialog = ADW_DIALOG(g_list_model_get_item(dialogs, i));
        defer([dialog](){ g_object_unref(dialog); });
        
        adw_dialog_force_close(dialog);
    }
}

static void
main_window_on_profiles_change(MainWindow* self, const orion::ProfilesChange& change)
{
    orion::ProfileId current_profile_id = main_window_get_current_profile_id(self);

    auto search_result_deleted = std::find(change.deleted.cbegin(), change.deleted.cend(), current_profile_id);
    if(search_result_deleted != change.deleted.cend())
    {
        // Close Bookmarks dialog and Settings dialog if they are open and belong to the deleted profile,
        // otherwise the main window would not be closed
        main_window_force_close_all_dialogs(self);

        gtk_window_close(GTK_WINDOW(self));
        return;
    }
    
    
    auto search_result_updated = std::find_if(
        change.updated.cbegin(),
        change.updated.cend(),
        [current_profile_id](orion::ProfileDto a){return a.id == current_profile_id;}
    );
    if(search_result_updated == change.updated.cend()) {
        return;
    }
    
    orion::ProfileDto updated_profile = *search_result_updated;

    GtkButton* profiles_button = header_bar_get_profiles_button(self->header_bar);

    orion::gtk::WeakRefWrapper label_weak(gtk_button_get_child(profiles_button));

    global_core_api->get_setting(
        current_profile_id,
        orion::settings::appearance::profiles_button_style,
        [label_weak,updated_profile](orion::GetSettingReply<orion::settings::ProfilesButtonStyle> reply){
            VERIFY_LOG(reply.err);

            auto label_strong = label_weak.lock();
            if(!label_strong) return;
            GtkLabel* label = GTK_LABEL(label_strong.get());
            
            orion::settings::ProfilesButtonStyle style = reply.value;
            
            std::string text = get_profile_icon_label_markup(style, updated_profile);
            gtk_label_set_markup(label, text.c_str());
        }
    );
}

void
main_window_refresh_bookmark_icon(MainWindow* self)
{
    orion::gtk::WeakRefWrapper self_weak(self);

    orion::IsCurrentTabBookmarkedQuery query{
        .window_id = main_window_get_window_id(self),
    };

    global_core_api->is_current_tab_bookmarked(query, [self_weak](orion::IsCurrentTabBookmarkedReply reply){
        VERIFY_LOG(reply.err);
        orion::log_verbose("main_window_refresh_bookmark_icon: is_bookmarked=%d current_tab_id=%lld uri=%s",
            reply.is_bookmarked, reply.current_tab_id, reply.address.c_str()
        );

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());

        GtkButton* button = header_bar_get_add_page_to_button(self->header_bar);
        gtk_button_set_icon_name(button, reply.is_bookmarked ? "sf-star-fill-symbolic" : "sf-star-symbolic");
    });
}

static void
on_bookmarks_change(MainWindow* self, const orion::BookmarksChange& change)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);

    bool should_refresh = !change.deleted.empty();

    for (const auto& bookmark : change.created) {
        if (bookmark.profile_id == profile_id) {
            // The bookmarked state of the current tab might have changed
            should_refresh = true;
            break;
        }
    }

    for (const auto& bookmark_dto : change.updated) {
        if (bookmark_dto.profile_id == profile_id) {
            // The bookmarked state of the current tab might have changed
            should_refresh = true;
            break;
        }
    }

    if (should_refresh) {
        main_window_refresh_bookmark_icon(self);
    }
}

static void
on_windows_change(MainWindow* self, const orion::WindowsChange& change)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);

    for (const auto& window_dto : change.updated) {
        if (profile_id == window_dto.profile_id && window_dto.selected_tab_id != window_dto.prev_selected_tab_id) {
            // The selected tab in this window has changed
            orion::TabId tab_id = window_dto.selected_tab_id;
            orion::log_verbose("on_windows_change: selected_tab_id changed: %lld -> %lld",
                window_dto.prev_selected_tab_id, tab_id
            );
            if (self->wrapper.trackpad_gestures) {
                self->wrapper.trackpad_gestures->cancel_active_swipe();
                self->wrapper.trackpad_gestures->sync_active_webview();
            }
            main_window_restore_active_edge_backgrounds(self);
            main_window_sync_fullscreen_offload(self);
            main_window_refresh_bookmark_icon(self);
            main_window_sync_page_zoom_button(self);
            main_window_sync_popup_blocked_button(self);
            main_window_on_current_website_change(self);
            if (self->sidebar_glass) {
                orion_wallpaper_glass_invalidate_content_reflection(self->sidebar_glass);
            }
        }

        if (change.updated_is_suspended && window_dto.is_suspended) {
            auto it = self->wrapper.tab_view_map->find(window_dto.id);
            if (it == self->wrapper.tab_view_map->end()) continue;

            OrionWebviewTabView* tab_view = it->second;
            g_object_unref(tab_view);
            self->wrapper.tab_view_map->erase(it);

            orion::log_verbose("tab_view_map: tab view %p with window_id %lld deleted (total %zu tab views in map)",
                tab_view, window_dto.id, self->wrapper.tab_view_map->size()
            );
        }
    }
    for (const auto& deleted : change.deleted) {
        if(self->wrapper.window_id == deleted.id)
        {
            gtk_window_close(GTK_WINDOW(self));
        }
    }
}

void
main_window_popup_settings_for_website(MainWindow* self)
{
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (!content) return;

    orion::Uri current_uri = orion_webview_tab_content_get_uri(content);
    std::string website = current_uri.authority();
    AdwDialog* dialog = settings_for_website_popover_new(website);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

orion::ProfileId
main_window_get_current_profile_id(MainWindow* win)
{
    return win->wrapper.profile_id;
}

WebExtensionsRuntime&
main_window_get_current_extensions_runtime(MainWindow* win)
{
    return *win->wrapper.profile_world->runtime();
}

WebExtensionWebViewFactory&
main_window_get_current_webview_factory(MainWindow* win)
{
    return *orion_app_get_web_view_factory(*win->wrapper.profile_world).lock();
}

orion::WindowId
main_window_get_window_id(MainWindow* win)
{
    return win->wrapper.window_id;
}

GtkPopover*
main_window_get_reader_unavailable_popover(MainWindow* win)
{
    if (win->reader_mode_unavailable_popover == NULL) {
        GtkBuilder* builder = gtk_builder_new_from_resource(GRESOURCE_PREFIX "/src/window/reader_mode_unavailable_popover.ui");
        win->reader_mode_unavailable_popover = GTK_POPOVER(gtk_builder_get_object(builder, "reader_mode_unavailable_popover"));
        gtk_widget_add_css_class(GTK_WIDGET(win->reader_mode_unavailable_popover), "cirrus-popover");
        gtk_popover_set_has_arrow(win->reader_mode_unavailable_popover, FALSE);
        GtkWidget* child = gtk_popover_get_child(win->reader_mode_unavailable_popover);
        if (child) {
            g_object_ref(child);
            gtk_popover_set_child(win->reader_mode_unavailable_popover, nullptr);
            GtkWidget* card = cirrus_glass_card_new(CK_CARD_POPOVER, 14.0f);
            cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 16, 18, 16, 18);
            cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
            gtk_popover_set_child(win->reader_mode_unavailable_popover, card);
            g_object_unref(child);
            g_signal_connect_swapped(win->reader_mode_unavailable_popover, "map",
                                     G_CALLBACK(cirrus_glass_card_animate_entrance), card);
        }
        gtk_widget_set_parent(GTK_WIDGET(win->reader_mode_unavailable_popover), GTK_WIDGET(win));
        g_object_unref(builder);
    }
    return win->reader_mode_unavailable_popover;
}

static void
on_privacy_button_clicked(GtkButton* button, gpointer user_data)
{
	MainWindow* win = MAIN_WINDOW(user_data);
	if (win->privacy_popover == NULL) {
		win->privacy_popover = privacy_popover_new();
		gtk_widget_set_parent(GTK_WIDGET(win->privacy_popover), GTK_WIDGET(win));
	}
	privacy_popover_refresh(PRIVACY_POPOVER(win->privacy_popover), win);
	graphene_point_t zero{};
	graphene_point_t pos{};
	if (!gtk_widget_compute_point(GTK_WIDGET(button), GTK_WIDGET(win), &zero, &pos)) {
		orion::log_warning("on_privacy_button_clicked: failed to compute point");
	}

	// Point the popover arrow to the button's bottom (vertically) center (horizontally)
	GdkRectangle rect{
		.x = int(pos.x + gtk_widget_get_width(GTK_WIDGET(button)) / 2),
		.y = int(pos.y + gtk_widget_get_height(GTK_WIDGET(button))),
		.width = 1,
		.height = 1,
	};
	gtk_popover_set_pointing_to(win->privacy_popover, &rect);
	gtk_popover_set_has_arrow(win->privacy_popover, TRUE);
	orion::gtk::install_popover_window_clamp(win->privacy_popover, 4, 10);
	orion::gtk::clamp_popover_to_window(win->privacy_popover, GTK_WIDGET(win), 4, 10);
	gtk_popover_popup(win->privacy_popover);
}

void
main_window_show_privacy_popover(MainWindow* self)
{
    on_privacy_button_clicked(header_bar_get_privacy_button(self->header_bar), self);
}

static void
on_rss_feeds_button_clicked(GtkButton* button, gpointer user_data)
{
	MainWindow* win = MAIN_WINDOW(user_data);
	if (win->rss_feeds_popover == NULL) {
		win->rss_feeds_popover = rss_feeds_popover_new();
		gtk_widget_set_parent(GTK_WIDGET(win->rss_feeds_popover), GTK_WIDGET(win));
	}
	graphene_point_t zero{};
	graphene_point_t pos{};
	if (!gtk_widget_compute_point(GTK_WIDGET(button), GTK_WIDGET(win), &zero, &pos)) {
		orion::log_warning("on_rss_feeds_button_clicked: failed to compute point");
	}

	// Point the popover arrow to the button's bottom (vertically) center (horizontally)
	GdkRectangle rect{
		.x = int(pos.x + gtk_widget_get_width(GTK_WIDGET(button)) / 2),
		.y = int(pos.y + gtk_widget_get_height(GTK_WIDGET(button))),
		.width = 1,
		.height = 1,
	};
	gtk_popover_set_pointing_to(win->rss_feeds_popover, &rect);
	gtk_popover_set_has_arrow(win->rss_feeds_popover, TRUE);
	orion::gtk::install_popover_window_clamp(win->rss_feeds_popover, 4, 10);
	orion::gtk::clamp_popover_to_window(win->rss_feeds_popover, GTK_WIDGET(win), 4, 10);
	gtk_popover_popup(win->rss_feeds_popover);
}

static void
on_page_tweaks_button_clicked(GtkButton* button, gpointer user_data)
{
    AdwDialog* dialog = page_tweaks_popover_new();
    adw_dialog_present(dialog, GTK_WIDGET(user_data));
}

SaveWindowPopover*
main_window_on_save_window(MainWindow* win)
{
	GtkButton* button = header_bar_get_window_list_button(win->header_bar);
	if (win->save_window_popover == NULL) {
		win->save_window_popover = save_window_popover_new();
		gtk_widget_set_parent(GTK_WIDGET(win->save_window_popover), GTK_WIDGET(win));
	}
	graphene_point_t zero{};
	graphene_point_t pos{};
	if (!gtk_widget_compute_point(GTK_WIDGET(button), GTK_WIDGET(win), &zero, &pos)) {
		orion::log_warning("main_window_on_save_window: failed to compute point");
	}

	// Point the popover arrow to the button's bottom (vertically) center (horizontally)
	GdkRectangle rect{
		.x = int(pos.x + gtk_widget_get_width(GTK_WIDGET(button)) / 2),
		.y = int(pos.y + gtk_widget_get_height(GTK_WIDGET(button))),
		.width = 1,
		.height = 1,
	};
	gtk_popover_set_pointing_to(win->save_window_popover, &rect);
	gtk_popover_set_has_arrow(win->save_window_popover, TRUE);
	orion::gtk::install_popover_window_clamp(win->save_window_popover, 4, 10);
	orion::gtk::clamp_popover_to_window(win->save_window_popover, GTK_WIDGET(win), 4, 10);
	gtk_popover_popup(win->save_window_popover);
    return SAVE_WINDOW_POPOVER(win->save_window_popover);
}

static void
on_add_page_to_button_clicked(GtkButton* button, gpointer user_data)
{
	adw_dialog_present(add_bookmark_dialog_new_init_from_current_page(MAIN_WINDOW(user_data)), GTK_WIDGET(user_data));
}

static void
on_history_button_clicked(GtkButton* button, MainWindow* win)
{
	adw_dialog_present(bookmarks_dialog_new(), GTK_WIDGET(win));
}

void
main_window_toggle_reader(MainWindow* self)
{
    //on_reader_mode_button_clicked(header_bar_get_reader_mode_button(self->header_bar), self);
    orion_webview_tab_view_toggle_reader_mode(main_window_get_webview_tab_view(self));
}

void
main_window_exit_reader_mode(MainWindow* self)
{
    orion_webview_tab_view_exit_reader_mode(main_window_get_webview_tab_view(self));
}

std::string
main_window_get_current_website(MainWindow* self)
{
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (!content) return std::string();

    orion::Uri current_uri = orion_webview_tab_content_get_uri(content);
    return current_uri.authority();
}

static void
on_window_list_button_clicked(GtkButton* button, MainWindow* win)
{
    AdwDialog* dialog = window_list_popover_new();
    adw_dialog_present(dialog, GTK_WIDGET(win));
}

void
main_window_on_edit_programmable_button(MainWindow* win, orion::ProgrammableButtonId id)
{
    GtkEntry* address_entry = header_bar_get_address_entry(win->header_bar);

    GtkPopover* programmable_button_popover = programmable_button_popover_new(id);
    gtk_widget_set_parent(GTK_WIDGET(programmable_button_popover), GTK_WIDGET(win));

	graphene_point_t zero{};
	graphene_point_t pos{};
	if (!gtk_widget_compute_point(GTK_WIDGET(address_entry), GTK_WIDGET(win), &zero, &pos)) {
		orion::log_warning("on_edit_programmable_button: failed to compute point");
	}

	// Point the popover arrow to the widget's bottom (vertically) center (horizontally)
	GdkRectangle rect{
		.x = int(pos.x + gtk_widget_get_width(GTK_WIDGET(address_entry)) / 2),
		.y = int(pos.y + gtk_widget_get_height(GTK_WIDGET(address_entry))),
		.width = 1,
		.height = 1,
	};
	gtk_popover_set_pointing_to(programmable_button_popover, &rect);
	gtk_popover_set_has_arrow(programmable_button_popover, TRUE);
    g_signal_connect(programmable_button_popover, "closed", G_CALLBACK(gtk_widget_unparent), NULL);
	orion::gtk::install_popover_window_clamp(programmable_button_popover, 4, 10);
	orion::gtk::clamp_popover_to_window(programmable_button_popover, GTK_WIDGET(win), 4, 10);
	gtk_popover_popup(programmable_button_popover);
    win->programmable_button_popover = programmable_button_popover;
}

void
main_window_activate_programmable_button_action(MainWindow* win, orion::ProgrammableButtonId id)
{
    if(win->wrapper.programmable_button_shortcut_map->contains(id))
    {
        auto& shortcut_strong = win->wrapper.programmable_button_shortcut_map->at(id);
        GtkShortcut* shortcut = GTK_SHORTCUT(shortcut_strong.get());
        GtkShortcutAction* action = gtk_shortcut_get_action(shortcut);
        GVariant* args = gtk_shortcut_get_arguments(shortcut);
        gtk_shortcut_action_activate(action, GtkShortcutActionFlags(0), GTK_WIDGET(win), args);
    }
}

void
main_window_show_certificates_dialog(MainWindow* self)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    GTlsCertificate* certificate = NULL;
    GTlsCertificateFlags tls_errors = static_cast<GTlsCertificateFlags>(0);
    const char* uri = NULL;

    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (content) {
        WebKitWebView* webview = orion_webview_tab_content_get_webview(content);
        if (webview) {
            gboolean has_tls_info = webkit_web_view_get_tls_info(webview, &certificate, &tls_errors);
            uri = webkit_web_view_get_uri(webview);
            if (!has_tls_info) {
                certificate = orion_webkit_webview_get_last_tls_certificate(ORION_WEBKIT_WEBVIEW(webview));
                tls_errors = orion_webkit_webview_get_last_tls_errors(ORION_WEBKIT_WEBVIEW(webview));
                uri = orion_webkit_webview_get_last_tls_uri(ORION_WEBKIT_WEBVIEW(webview));
            }
        }
    }

    adw_dialog_present(certificate_info_dialog_new(certificate, tls_errors, uri), GTK_WIDGET(self));
#else
    adw_dialog_present(certificate_info_dialog_new(), GTK_WIDGET(self));
#endif
}

void
main_window_show_popup_blocked_message(MainWindow* self)
{
    header_bar_show_popup_blocked_message(self->header_bar);
}

static void
on_certificates_button_clicked(GtkButton* button, MainWindow* win)
{
    main_window_show_certificates_dialog(win);
}

// Status Bar
void
main_window_show_link_overlay(MainWindow* window, const char* url)
{
    if (!orion::gtk::get_boolean_action_state(G_ACTION_MAP(window), "toggle-show-status-bar-on-link-hover")) {
        return;
    }

    gtk_label_set_text(window->link_label, url);
    if (!window->is_displaying_link_overlay)
    {
        gtk_revealer_set_transition_duration(window->link_overlay_revealer, 110);
        gtk_revealer_set_reveal_child(window->link_overlay_revealer, TRUE);
        window->is_displaying_link_overlay = TRUE;
    }
}

void
main_window_hide_link_overlay(MainWindow* window)
{
    if (window->is_displaying_link_overlay)
    {
        gtk_revealer_set_transition_duration(window->link_overlay_revealer, 180);
        gtk_revealer_set_reveal_child(window->link_overlay_revealer, FALSE);

        window->is_displaying_link_overlay = FALSE;
    }
}

// Find in Page
void
main_window_show_find_bar(MainWindow* self)
{
    gtk_widget_set_visible(GTK_WIDGET(self->find_bar), TRUE);
    find_bar_focus_entry(self->find_bar);
}

void
main_window_show_find_bar_with_text(MainWindow* self, const std::string& text)
{
    gtk_widget_set_visible(GTK_WIDGET(self->find_bar), TRUE);
    find_bar_set_text_and_search(self->find_bar, text);
    find_bar_focus_entry(self->find_bar);
}

void
main_window_hide_find_bar(MainWindow* self)
{
    const gboolean was_visible = gtk_widget_get_visible(GTK_WIDGET(self->find_bar));
    gtk_widget_set_visible(GTK_WIDGET(self->find_bar), FALSE);

    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (content) {
        orion_webview_tab_content_find_finish(content);
        if (was_visible) {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
            if (WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(content)) {
                gtk_widget_grab_focus(GTK_WIDGET(webview));
                return;
            }
#endif
            gtk_widget_grab_focus(GTK_WIDGET(content));
        }
    }
}

gboolean
main_window_get_find_bar_visible(MainWindow* self)
{
    return gtk_widget_get_visible(GTK_WIDGET(self->find_bar));
}

void main_window_refresh_find_search(MainWindow* self)
{
    find_bar_refresh_search(self->find_bar);
}

// Call this when JavaScript requested fullscreen (eg., YouTube video)
void
main_window_set_is_webkit_fullscreen(MainWindow* window, gboolean is_fullscreened)
{
    window->webkit_fullscreen = is_fullscreened;
    main_window_sync_fullscreen_offload(window);
    main_window_set_is_borderless(window, is_fullscreened, TRUE);
}

void
main_window_set_is_borderless(MainWindow* self, gboolean is_borderless, gboolean from_webkit)
{
    if (!from_webkit) {
        self->window_borderless = is_borderless;
    }
    gboolean current_state = main_window_get_is_borderless(self);
    orion::log_debug(
        "main_window_set_is_borderless: window_borderless=%d is_borderless=%d from_webkit=%d current_state=%d",
        self->window_borderless, is_borderless, from_webkit, current_state
    );
    if (is_borderless) {
        if (current_state) {
            // Already in borderless mode, sync webkit fullscreen mode (that possibly changed)
            main_window_sync_borderless_state(self);
        } else {
            gtk_window_fullscreen(GTK_WINDOW(self));
        }
    } else {
        if (self->window_borderless) {
            main_window_sync_borderless_state(self);
        } else {
            gtk_window_unfullscreen(GTK_WINDOW(self));
        }
    }
}

void
main_window_load_bookmark(MainWindow* win, std::string bookmark_address)
{
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(view);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);

    global_core_api->get_setting(profile_id, orion::settings::browsing::open_bookmarks_in_new_tabs,
        [wrapped_ref, bookmark_address](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(wrapped_ref->get());
            if(view)
            {
                if(reply.value) orion_webview_tab_view_new_tab_with_uri(view, bookmark_address.c_str());
                else orion_webview_tab_view_load_uri(view, orion::Uri::parse_strict(bookmark_address.c_str()));
                g_object_unref(view);
            }
        });
}

OrionWebviewTabView*
main_window_get_webview_tab_view(MainWindow* win)
{
    return win->page_content_tabview;
}

Sidebar*
main_window_get_sidebar(MainWindow* win)
{
    return win->sidebar;
}

AdwOverlaySplitView*
main_window_get_js_sidebar_split_view(MainWindow* win)
{
    return win->js_sidebar_split_view;
}

TabBar*
main_window_get_tab_bar(MainWindow* win)
{
    return win->tab_bar;
}

GtkPopover*
main_window_get_window_list_popover(MainWindow* win)
{
	return win->window_list_popover;
}

GtkWidget*
main_window_get_last_right_clicked_widget(MainWindow* win)
{
    return MAIN_WINDOW(win)->last_right_clicked_widget;
}

void
main_window_set_last_right_clicked_widget(MainWindow* win, GtkWidget* widget)
{
    MAIN_WINDOW(win)->last_right_clicked_widget = widget;
}

ContextMenuData*
main_window_get_context_menu_data(MainWindow* win)
{
    return &MAIN_WINDOW(win)->wrapper.context_menu_data;
}

double
main_window_get_mouse_x(MainWindow* win)
{
    return MAIN_WINDOW(win)->mouse_x;
}

double
main_window_get_mouse_y(MainWindow* win)
{
    return MAIN_WINDOW(win)->mouse_y;
}

void
main_window_set_context_menu_data(MainWindow* win, ContextMenuData data)
{
    MAIN_WINDOW(win)->wrapper.context_menu_data = std::move(data);
}

static void
on_sidebar_button_clicked(gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(user_data);
    main_window_set_show_sidebar_setting(win, FALSE);
}

static AdwTabPage*
on_create_tab(AdwTabOverview* self, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(user_data);

    orion_webview_tab_view_new_tab(win->page_content_tabview);

    // Note that this callback must not return void but has to return AdwTabPage* (as per documentation) and it must
    // return a valid Adwaita page (we must not return NULL). Otherwise, Adwaita critical error is triggered and
    // a crash in flatpak app may happen. But we create our tabs asynchronously so we cannot return the actual
    // new tab page here synchronously. As a workaround, we return the currently selected page, which should always
    // be valid. It seems to work fine with our tabs change observers.

    return orion_webview_tab_view_get_selected_page(win->page_content_tabview);
}

static void
on_main_window_drop_controller_motion_enter(GtkDropControllerMotion* self, gdouble x, gdouble y, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(user_data);
    if(win->dnd_hover_timeout_handler) return;
    if(gtk_window_is_active(GTK_WINDOW(win))) return;

    //main_window_focus(win, [](){});
    GWeakRef* ref = g_new(GWeakRef, 1);
    g_weak_ref_init(ref, win);
    
    win->dnd_hover_timeout_handler = g_timeout_add_full(G_PRIORITY_DEFAULT, 1500, [](gpointer user_data){
        GWeakRef* ref = (GWeakRef*)user_data;
        MainWindow* win = MAIN_WINDOW(g_weak_ref_get(ref));
        if(win)
        {
            defer([win]{g_object_unref(win);});
            //sadly does not actually bring the window to the front on ubuntu 25.04
            gtk_window_present(GTK_WINDOW(win));
        }
        return FALSE;
    }, ref, [](gpointer data){
        GWeakRef* ref = (GWeakRef*)data;
        MainWindow* win = MAIN_WINDOW(g_weak_ref_get(ref));
        if(win)
        {
            defer([win]{g_object_unref(win);});
            win->dnd_hover_timeout_handler = 0;
        }
        g_weak_ref_clear(ref);
        g_free(data);
    });
}

static void
on_main_window_drop_controller_motion_leave(AdwTabOverview* self, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(user_data);
    if(win->dnd_hover_timeout_handler)
    {
        g_source_remove(win->dnd_hover_timeout_handler);
    }
}


static gboolean
on_main_window_drop_target_accept(GtkDropTarget* target, GdkDrop* drop, gpointer user_data)
{
    GdkContentFormats* formats = gdk_drop_get_formats(drop);
    return gdk_content_formats_contain_gtype(formats, ADW_TYPE_TAB_PAGE);
}

static gboolean
on_main_window_drop_target_drop(GtkDropTarget* target, const GValue* value, gdouble x, gdouble y, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(g_value_get_object(value));
    GtkWidget* child = adw_tab_page_get_child(page);
    OrionWebviewTabView* original_view = ORION_WEBVIEW_TAB_VIEW(gtk_widget_get_ancestor(child, ORION_WEBVIEW_TAB_VIEW_TYPE));
    AdwTabView* original_tabview = orion_webview_tab_view_get_actual_view(original_view);
    if(original_view != win->page_content_tabview)
    {
        AdwTabView* this_view = orion_webview_tab_view_get_actual_view(win->page_content_tabview);
        int pos = adw_tab_view_get_n_pages(this_view);

        GAction* setting = g_action_map_lookup_action(G_ACTION_MAP(win), "show-nested-tabs");
        GVariant* state = g_action_get_state(setting);
        defer([state]{ g_variant_unref(state); });
        orion_webview_tab_view_transfer_page(
            win->page_content_tabview, page, pos, original_tabview, g_variant_get_boolean(state), false
        );
    }

    return TRUE;
}

static void
on_mouse_motion(MainWindow* win, gdouble x, gdouble y, gpointer user_data)
{
    win->mouse_x = x;
    win->mouse_y = y;
}

static gboolean
on_main_window_key_pressed(TabSwitcher* tab_switcher, guint keyval, guint keycode, GdkModifierType state,
    GtkEventControllerKey* self)
{
    if(keyval == GDK_KEY_Control_L || keyval == GDK_KEY_Control_R)
    {
        tab_switcher_increment_ctrl_count(tab_switcher, keyval == GDK_KEY_Control_L);
    }
    return FALSE;
}

static gboolean
on_main_window_key_released(TabSwitcher* tab_switcher, guint keyval, guint keycode, GdkModifierType state,
    GtkEventControllerKey* self)
{
    if(keyval == GDK_KEY_Control_L || keyval == GDK_KEY_Control_R)
    {
        tab_switcher_decrement_ctrl_count(tab_switcher, keyval == GDK_KEY_Control_L);
    }
    return FALSE;
}

static void
on_main_window_notify_is_active(MainWindow* win, GParamSpec* pspec, gpointer user_data)
{
    if(!gtk_window_is_active(GTK_WINDOW(win)))
    {
        tab_switcher_reset_ctrl_count(win->tab_switcher);
    }
}

static void
main_window_unfocus_editable_if_clicked_outside(MainWindow* win, gdouble x, gdouble y)
{
    if (!win) return;
    if (win->command_bar && command_bar_is_open(win->command_bar)) {
        return;
    }

    if (GListModel* dialogs = adw_application_window_get_dialogs(ADW_APPLICATION_WINDOW(win))) {
        const guint n_dialogs = g_list_model_get_n_items(dialogs);
        g_object_unref(dialogs);
        if (n_dialogs > 0) {
            return;
        }
    }

    GtkWidget* focused = gtk_window_get_focus(GTK_WINDOW(win));
    if (!focused) return;

    // Do not interfere with inputs hosted inside open popovers
    if (gtk_widget_get_ancestor(focused, GTK_TYPE_POPOVER) != nullptr) {
        return;
    }

    auto is_editable_widget = [](GtkWidget* w) -> bool {
        return w && (GTK_IS_EDITABLE(w) || GTK_IS_TEXT(w) || GTK_IS_ENTRY(w) || GTK_IS_SEARCH_ENTRY(w));
    };

    GtkWidget* target_entry = nullptr;
    for (GtkWidget* w = focused; w != nullptr && w != GTK_WIDGET(win); w = gtk_widget_get_parent(w)) {
        if (ORION_IS_ADDRESS_ENTRY(w) || GTK_IS_ENTRY(w) || GTK_IS_SEARCH_ENTRY(w) ||
            gtk_widget_has_css_class(w, "sp-search-bar"))
        {
            target_entry = w;
            if (ORION_IS_ADDRESS_ENTRY(w) || gtk_widget_has_css_class(w, "sp-search-bar")) {
                break;
            }
        }
    }
    if (!target_entry && is_editable_widget(focused)) {
        target_entry = focused;
    }
    if (!target_entry) {
        return;
    }

    graphene_rect_t rect{};
    if (gtk_widget_compute_bounds(target_entry, GTK_WIDGET(win), &rect)) {
        const graphene_point_t pt = GRAPHENE_POINT_INIT(static_cast<float>(x), static_cast<float>(y));
        if (graphene_rect_contains_point(&rect, &pt)) {
            return;
        }
    }

    gtk_window_set_focus(GTK_WINDOW(win), nullptr);
}

static void
on_main_window_primary_pressed(MainWindow* win, gint n_press, gdouble x, gdouble y)
{
    (void)n_press;
    main_window_cancel_initial_address_focus(win);
    g_signal_emit(win, signals[SIG_PRIMARY_PRESSED], 0, x, y);
    main_window_unfocus_editable_if_clicked_outside(win, x, y);
    //main_window_popdown_all_popovers(win);
}

static gboolean
page_content_overlay_get_child_position(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation,
    gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    if (!self || !self->wrapper.trackpad_gestures) return FALSE;
    return self->wrapper.trackpad_gestures->get_overlay_child_position(overlay, widget, allocation);
}

static gboolean
tab_switcher_overlay_get_child_position(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation,
    gpointer user_data)
{
    int overlay_width = gtk_widget_get_width(GTK_WIDGET(overlay));
    int overlay_height = gtk_widget_get_height(GTK_WIDGET(overlay));

    if (APP_IS_COMMAND_BAR(widget)) {
        allocation->x = 0;
        allocation->y = 0;
        allocation->width = overlay_width;
        allocation->height = overlay_height;
        command_bar_update_layout(APP_COMMAND_BAR(widget), overlay_height);
        return TRUE;
    }

    int hor_min, hor_nat, hor_min_baseline, hor_nat_baseline;
    int ver_min, ver_nat, ver_min_baseline, ver_nat_baseline;
    gtk_widget_measure(widget, GTK_ORIENTATION_HORIZONTAL, -1, &hor_min, &hor_nat, &hor_min_baseline, &hor_nat_baseline);

    if(hor_nat<overlay_width)
    {
        allocation->width = hor_nat;
        allocation->x = overlay_width/2 - hor_nat/2;
    }
    else if(hor_min<overlay_width)
    {
        allocation->width = overlay_width;
        allocation->x = 0;
    }
    else
    {
        return FALSE;
    }

    gtk_widget_measure(
        widget, GTK_ORIENTATION_VERTICAL, allocation->width, &ver_min, &ver_nat, &ver_min_baseline, &ver_nat_baseline
    );

    if(ver_nat<overlay_height)
    {
        allocation->height = ver_nat;
        allocation->y = overlay_height/2 - ver_nat/2;
    }
    else if(ver_min<overlay_height)
    {
        allocation->height = overlay_height;
        allocation->y = 0;
    }
    else
    {
        return FALSE;
    }

    return TRUE;
}

BookmarksBar*
main_window_get_bookmarks_bar(MainWindow* self)
{
    return self->bookmarks_bar;
}

void
main_window_show_command_bar(MainWindow* self, const std::string& initial_text, bool replace_current_tab)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (self->command_bar) {
        command_bar_open(self->command_bar, initial_text, replace_current_tab);
    }
}

void
main_window_close_command_bar(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (self->command_bar) {
        command_bar_close(self->command_bar);
    }
}

void
main_window_toggle_command_bar(MainWindow* self, bool replace_current_tab)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (!self->command_bar) return;
    if (command_bar_is_open(self->command_bar)) {
        command_bar_dismiss(self->command_bar);
    } else {
        command_bar_open(self->command_bar, "", replace_current_tab);
    }
}

void
main_window_toggle_command_bar_tabs(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (!self->command_bar) return;
    command_bar_toggle_tabs_scope(self->command_bar);
}

gboolean
main_window_is_command_bar_open(MainWindow* self)
{
    g_return_val_if_fail(MAIN_IS_WINDOW(self), FALSE);
    return self->command_bar ? command_bar_is_open(self->command_bar) : FALSE;
}

void
main_window_invalidate_command_bar_library(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (self->command_bar) {
        command_bar_invalidate_library(self->command_bar);
    }
}

static gboolean
main_window_should_auto_hide_toolbar(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self)) return FALSE;
    if (self->focus_mode || self->webkit_fullscreen) return TRUE;
    if (main_window_get_is_borderless(self)) {
        gboolean always_show = orion::gtk::get_boolean_action_state(
            G_ACTION_MAP(self), "always-show-toolbar-in-fullscreen");
        return !always_show;
    }
    return self->ui_hidden;
}

void
main_window_reveal_toolbar_for_address_focus(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (!self->main_ui_revealer) return;
    if (!gtk_revealer_get_reveal_child(self->main_ui_revealer) || self->ui_hidden) {
        self->toolbar_revealed_for_address_focus = TRUE;
        self->ui_hidden = FALSE;
        set_top_bar_visible(self, TRUE);
    }
}

void
main_window_maybe_rehide_toolbar_after_address_focus(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    if (!self->toolbar_revealed_for_address_focus) return;
    self->toolbar_revealed_for_address_focus = FALSE;
    if (main_window_should_auto_hide_toolbar(self)) {
        set_top_bar_visible(self, FALSE);
        self->ui_hidden = TRUE;
    }
}

static void
main_window_focus_sidebar_primary_widget(MainWindow* self)
{
    if (!self || !self->sidebar) return;
    const char* page = sidebar_get_visible_page(self->sidebar);
    if (g_strcmp0(page, "tabs") == 0) {
        if (GtkListView* tabs_lv = sidebar_get_tabs_list_view(self->sidebar)) {
            if (gtk_widget_get_mapped(GTK_WIDGET(tabs_lv)) &&
                gtk_widget_grab_focus(GTK_WIDGET(tabs_lv))) {
                return;
            }
        }
        if (GtkGridView* pinned_gv = sidebar_get_pinned_tabs_grid_view(self->sidebar)) {
            if (gtk_widget_get_mapped(GTK_WIDGET(pinned_gv)) &&
                gtk_widget_grab_focus(GTK_WIDGET(pinned_gv))) {
                return;
            }
        }
    } else if (g_strcmp0(page, "bookmarks") == 0) {
        if (GtkColumnView* bm_cv = sidebar_get_bookmarks_column_view(self->sidebar)) {
            if (gtk_widget_get_mapped(GTK_WIDGET(bm_cv)) &&
                gtk_widget_grab_focus(GTK_WIDGET(bm_cv))) {
                return;
            }
        }
    }
    gtk_widget_child_focus(GTK_WIDGET(self->sidebar), GTK_DIR_TAB_FORWARD);
}

static bool
main_window_try_focus_displayed_webview(MainWindow* self)
{
    if (!self) return false;
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (!content) return false;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(content)) {
        if (gtk_widget_get_mapped(GTK_WIDGET(webview)) &&
            gtk_widget_grab_focus(GTK_WIDGET(webview))) {
            return true;
        }
    }
#endif
    return false;
}

static void
main_window_focus_displayed_webview(MainWindow* self)
{
    if (!self) return;
    if (main_window_try_focus_displayed_webview(self)) {
        return;
    }
    if (OrionWebviewTabContent* content = main_window_get_current_tab_content(self)) {
        gtk_widget_grab_focus(GTK_WIDGET(content));
    }
}

static bool
main_window_has_open_dialogs(MainWindow* self)
{
    if (!self) return false;
    if (GListModel* dialogs = adw_application_window_get_dialogs(ADW_APPLICATION_WINDOW(self))) {
        const guint n_dialogs = g_list_model_get_n_items(dialogs);
        g_object_unref(dialogs);
        return n_dialogs > 0;
    }
    return false;
}

static void
main_window_maybe_apply_initial_address_focus(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->initial_address_focus_pending) {
        return;
    }
    if (!gtk_window_is_active(GTK_WINDOW(self)) ||
        main_window_is_command_bar_open(self) ||
        main_window_get_find_bar_visible(self) ||
        main_window_is_tab_overview_active_or_closing(self) ||
        main_window_is_tab_switcher_visible(self) ||
        main_window_has_open_dialogs(self)) {
        return;
    }

    GtkEntry* entry = self->header_bar ? header_bar_get_address_entry(self->header_bar) : nullptr;
    if (!entry || !ORION_IS_ADDRESS_ENTRY(entry) || !gtk_widget_get_mapped(GTK_WIDGET(entry))) {
        return;
    }

    g_action_group_activate_action(G_ACTION_GROUP(self), "select-address-entry", NULL);

    if (self->initial_tabs_loaded && self->initial_toolbar_ready &&
        orion_address_entry_has_focus(ORION_ADDRESS_ENTRY(entry))) {
        self->initial_address_focus_pending = FALSE;
        g_clear_handle_id(&self->initial_address_focus_timer_id, g_source_remove);
    }
}

static void
main_window_schedule_initial_address_focus(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->initial_address_focus_pending) {
        return;
    }

    main_window_maybe_apply_initial_address_focus(self);
    if (!self->initial_address_focus_pending) {
        return;
    }

    g_idle_add_once([](gpointer data) {
        MainWindow* w = MAIN_WINDOW(data);
        main_window_maybe_apply_initial_address_focus(w);
        g_object_unref(w);
    }, g_object_ref(self));

    if (self->initial_address_focus_timer_id == 0) {
        orion::gtk::WeakRefWrapper win_weak(self);
        auto* weak_copy = new orion::gtk::WeakRefWrapper(win_weak);
        self->initial_address_focus_timer_id = g_timeout_add_full(
            G_PRIORITY_DEFAULT,
            60,
            [](gpointer data) -> gboolean {
                auto* wref = static_cast<orion::gtk::WeakRefWrapper*>(data);
                if (auto win_strong = wref->lock()) {
                    MainWindow* w = MAIN_WINDOW(win_strong.get());
                    w->initial_address_focus_timer_id = 0;
                    main_window_maybe_apply_initial_address_focus(w);
                }
                return G_SOURCE_REMOVE;
            },
            weak_copy,
            [](gpointer data) {
                delete static_cast<orion::gtk::WeakRefWrapper*>(data);
            });
    }
}

void
main_window_notify_toolbar_ready(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    self->initial_toolbar_ready = TRUE;
    if (self->initial_address_focus_pending) {
        main_window_schedule_initial_address_focus(self);
    }
}

gboolean
main_window_is_initial_address_focus_pending(MainWindow* self)
{
    return (self && MAIN_IS_WINDOW(self) && self->initial_address_focus_pending) ? TRUE : FALSE;
}

void
main_window_cancel_initial_address_focus(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self)) return;
    self->initial_address_focus_pending = FALSE;
    g_clear_handle_id(&self->initial_address_focus_timer_id, g_source_remove);
}

void
main_window_clear_pending_webview_focus_on_activate(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self)) return;
    self->pending_focus_webview_on_activate = FALSE;
}

void
main_window_focus_page_content_for_navigation(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self)) return;

    main_window_cancel_initial_address_focus(self);
    if (self->page_content_tabview) {
        orion_webview_tab_view_cancel_pending_address_focus(self->page_content_tabview);
    }

    if (self->header_bar) {
        if (GtkEntry* entry = header_bar_get_address_entry(self->header_bar)) {
            if (ORION_IS_ADDRESS_ENTRY(entry)) {
                orion_address_entry_clear_focus_for_navigation(ORION_ADDRESS_ENTRY(entry));
            }
        }
    }

    if (GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(self))) {
        bool should_clear = false;
        if (self->sidebar && (focus == GTK_WIDGET(self->sidebar) || gtk_widget_is_ancestor(focus, GTK_WIDGET(self->sidebar)))) {
            should_clear = true;
        } else {
            for (GtkWidget* w = focus; w != nullptr; w = gtk_widget_get_parent(w)) {
                if (GTK_IS_EDITABLE(w) || GTK_IS_TEXT(w) || GTK_IS_ENTRY(w) || GTK_IS_SEARCH_ENTRY(w)) {
                    should_clear = true;
                    break;
                }
            }
        }
        if (should_clear) {
            gtk_window_set_focus(GTK_WINDOW(self), nullptr);
        }
    }

    if (!gtk_window_is_active(GTK_WINDOW(self))) {
        self->pending_focus_webview_on_activate = TRUE;
        return;
    }

    self->pending_focus_webview_on_activate = FALSE;
    if (main_window_is_command_bar_open(self) ||
        main_window_get_find_bar_visible(self) ||
        main_window_is_tab_overview_active_or_closing(self) ||
        main_window_is_tab_switcher_visible(self) ||
        main_window_has_open_dialogs(self)) {
        return;
    }

    if (main_window_try_focus_displayed_webview(self)) {
        return;
    }

    // If a new tab or Start Page -> WebView transition is still mapping its WebKitWebView
    // asynchronously, retry briefly until the WebView maps and accepts keyboard focus
    // (stopping immediately if the user focuses the address bar or opens another overlay).
    struct DeferredWebViewFocus {
        orion::gtk::WeakRefWrapper win_weak;
        int attempts_left = 16;
    };
    auto* state = new DeferredWebViewFocus{ orion::gtk::WeakRefWrapper(self), 16 };
    g_timeout_add_full(
        G_PRIORITY_DEFAULT,
        50,
        [](gpointer data) -> gboolean {
            auto* st = static_cast<DeferredWebViewFocus*>(data);
            auto win_strong = st->win_weak.lock();
            if (!win_strong) {
                return G_SOURCE_REMOVE;
            }
            MainWindow* w = MAIN_WINDOW(win_strong.get());
            if (!gtk_window_is_active(GTK_WINDOW(w)) ||
                main_window_is_command_bar_open(w) ||
                main_window_get_find_bar_visible(w) ||
                main_window_is_tab_overview_active_or_closing(w) ||
                main_window_is_tab_switcher_visible(w) ||
                main_window_has_open_dialogs(w)) {
                return G_SOURCE_REMOVE;
            }
            if (w->page_content_tabview &&
                orion_webview_tab_view_wants_address_focus(w->page_content_tabview)) {
                return G_SOURCE_REMOVE;
            }
            if (w->header_bar) {
                if (GtkEntry* entry = header_bar_get_address_entry(w->header_bar)) {
                    if (ORION_IS_ADDRESS_ENTRY(entry) &&
                        orion_address_entry_has_focus(ORION_ADDRESS_ENTRY(entry))) {
                        return G_SOURCE_REMOVE;
                    }
                }
            }
            if (main_window_try_focus_displayed_webview(w)) {
                return G_SOURCE_REMOVE;
            }
            return (--st->attempts_left > 0) ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
        },
        state,
        [](gpointer data) {
            delete static_cast<DeferredWebViewFocus*>(data);
        });
}

void
main_window_cycle_focus_region(MainWindow* self, gboolean backwards)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));

    enum class FocusRegion { WebView, AddressBar, Sidebar };
    const bool sidebar_visible =
        self->overlay_split_view &&
        adw_overlay_split_view_get_show_sidebar(self->overlay_split_view) &&
        self->sidebar &&
        gtk_widget_get_mapped(GTK_WIDGET(self->sidebar));

    std::vector<FocusRegion> regions = { FocusRegion::WebView, FocusRegion::AddressBar };
    if (sidebar_visible) {
        regions.push_back(FocusRegion::Sidebar);
    }

    GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(self));
    GtkEntry* address_entry = self->header_bar ? header_bar_get_address_entry(self->header_bar) : nullptr;

    FocusRegion current = FocusRegion::WebView;
    if (focus && address_entry &&
        (focus == GTK_WIDGET(address_entry) || gtk_widget_is_ancestor(focus, GTK_WIDGET(address_entry)))) {
        current = FocusRegion::AddressBar;
    } else if (focus && sidebar_visible &&
        (focus == GTK_WIDGET(self->sidebar) || gtk_widget_is_ancestor(focus, GTK_WIDGET(self->sidebar)))) {
        current = FocusRegion::Sidebar;
    }

    int cur_idx = 0;
    for (int i = 0; i < static_cast<int>(regions.size()); ++i) {
        if (regions[i] == current) {
            cur_idx = i;
            break;
        }
    }
    const int n = static_cast<int>(regions.size());
    const int next_idx = (cur_idx + (backwards ? -1 : 1) + n) % n;

    switch (regions[next_idx]) {
        case FocusRegion::AddressBar:
            main_window_reveal_toolbar_for_address_focus(self);
            if (address_entry) {
                if (ORION_IS_ADDRESS_ENTRY(address_entry)) {
                    orion_address_entry_focus_and_select(ORION_ADDRESS_ENTRY(address_entry));
                } else {
                    gtk_widget_grab_focus(GTK_WIDGET(address_entry));
                }
            }
            break;
        case FocusRegion::Sidebar:
            main_window_focus_sidebar_primary_widget(self);
            break;
        case FocusRegion::WebView:
            main_window_focus_displayed_webview(self);
            break;
    }
}

gboolean
main_window_handle_tab_switcher_key(MainWindow* self, guint keyval, GdkModifierType state)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->tab_switcher ||
        !gtk_widget_get_visible(GTK_WIDGET(self->tab_switcher))) {
        return FALSE;
    }

    // Let Ctrl+Tab / Ctrl+Shift+Tab pass through so switcher cycling continues as before.
    if ((keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab) &&
        (state & GDK_CONTROL_MASK) != 0) {
        return FALSE;
    }

    switch (keyval) {
        case GDK_KEY_Escape:
            tab_switcher_cancel(self->tab_switcher);
            return TRUE;
        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter:
            tab_switcher_commit(self->tab_switcher);
            return TRUE;
        case GDK_KEY_Right:
        case GDK_KEY_Down:
            tab_switcher_step(self->tab_switcher, 1);
            return TRUE;
        case GDK_KEY_Left:
        case GDK_KEY_Up:
            tab_switcher_step(self->tab_switcher, -1);
            return TRUE;
        case GDK_KEY_w:
        case GDK_KEY_W:
            tab_switcher_close_highlighted_tab(self->tab_switcher);
            return TRUE;
        default:
            return FALSE;
    }
}

gboolean
main_window_is_tab_switcher_visible(MainWindow* self)
{
    return (self && MAIN_IS_WINDOW(self) && self->tab_switcher &&
            gtk_widget_get_visible(GTK_WIDGET(self->tab_switcher)))
        ? TRUE
        : FALSE;
}

gboolean
main_window_is_omnibox_popover_open(MainWindow* self)
{
    g_return_val_if_fail(MAIN_IS_WINDOW(self), FALSE);
    if (!self->header_bar) return FALSE;
    GtkEntry* entry = header_bar_get_address_entry(self->header_bar);
    if (!entry || !ORION_IS_ADDRESS_ENTRY(entry)) return FALSE;
    return orion_address_entry_is_omnibox_popover_open(ORION_ADDRESS_ENTRY(entry));
}

const std::map<orion::WindowId, OrionWebviewTabView*>&
main_window_get_tab_view_map(MainWindow* self)
{
    static const std::map<orion::WindowId, OrionWebviewTabView*> empty_map;
    g_return_val_if_fail(MAIN_IS_WINDOW(self), empty_map);
    return self->wrapper.tab_view_map ? *self->wrapper.tab_view_map : empty_map;
}

OrionWebviewTabContainer*
main_window_get_orion_webview_tab_container_by_tab_id(MainWindow* win, orion::TabId tab_id)
{
    OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(win);
    if (!tab_view) return NULL;
    AdwTabPage* page = orion_webview_tab_view_get_page_with_tab_id(tab_view, tab_id);
    if (!page) return NULL;
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    return container;
}

OtherTabsAudioState
main_window_get_other_tabs_audio_state(MainWindow* win, orion::TabId current_tab_id)
{
    OtherTabsAudioState state{};
    AdwTabView* tab_view = orion_webview_tab_view_get_actual_view(main_window_get_webview_tab_view(win));
    int n_pages = adw_tab_view_get_n_pages(tab_view);
    for(int i = 0; i < n_pages; i++)
    {
        AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
        if(orion_webview_tab_container_get_id(container).value == current_tab_id.value) continue;
        if(orion_webview_tab_container_get_is_playing_audio(container))
        {
            state.any_playing = true;
            if(!orion_webview_tab_container_get_is_muted(container))
            {
                state.any_playing_unmuted = true;
            }
        }
    }
    return state;
}

OrionWebviewTabContent*
main_window_get_orion_webview_tab_content_by_tab_id(MainWindow* win, orion::TabId tab_id)
{
    OrionWebviewTabContainer* container = main_window_get_orion_webview_tab_container_by_tab_id(win, tab_id);
    if (!container) return NULL;
    return orion_webview_tab_container_get_content(container);
}

void
on_new_tab_button_clicked(MainWindow* win)
{
    g_return_if_fail(MAIN_IS_WINDOW(win));
    on_create_tab(win->tab_overview, win);
}

void
main_window_switch_to_sidebar_page(MainWindow* win, const char* page_name)
{
    sidebar_switch_to_page(win->sidebar, page_name);
}

void
main_window_popdown_all_popovers(MainWindow* win)
{
    GtkPopover* popovers[] = {
        win->window_list_popover,
        win->save_window_popover,
        win->programmable_button_popover,
    };

    for (GtkPopover* p : popovers) {
        if (p) {
            gtk_popover_popdown(p);
        }
    }
    
    sidebar_popdown_all_popovers(win->sidebar);
    header_bar_popdown_all_popovers(win->header_bar);
}

void
main_window_show_downloads_popover(MainWindow* self)
{
    g_return_if_fail(MAIN_IS_WINDOW(self));
    GtkWidget* anchor = GTK_WIDGET(header_bar_get_downloads_button(self->header_bar));
    if (!anchor || !gtk_widget_get_mapped(anchor)) {
        anchor = GTK_WIDGET(self->header_bar);
    }

    if (!self->downloads_popover) {
        self->downloads_popover = downloads_dialog_new();
        gtk_popover_set_has_arrow(self->downloads_popover, FALSE);
        gtk_popover_set_position(self->downloads_popover, GTK_POS_BOTTOM);
        gtk_widget_set_parent(GTK_WIDGET(self->downloads_popover), GTK_WIDGET(self));
        orion::gtk::install_popover_window_clamp(self->downloads_popover, 8, 10);
    } else if (gtk_widget_get_parent(GTK_WIDGET(self->downloads_popover)) != GTK_WIDGET(self)) {
        gtk_widget_unparent(GTK_WIDGET(self->downloads_popover));
        gtk_widget_set_parent(GTK_WIDGET(self->downloads_popover), GTK_WIDGET(self));
    }

    if (gtk_widget_get_visible(GTK_WIDGET(self->downloads_popover))) {
        gtk_popover_popdown(self->downloads_popover);
    } else {
        graphene_rect_t anchor_bounds{};
        if (anchor && gtk_widget_compute_bounds(anchor, GTK_WIDGET(self), &anchor_bounds)) {
            GdkRectangle rect{
                .x = static_cast<int>(std::lround(anchor_bounds.origin.x)),
                .y = static_cast<int>(std::lround(anchor_bounds.origin.y)),
                .width = std::max(1, static_cast<int>(std::lround(anchor_bounds.size.width))),
                .height = std::max(1, static_cast<int>(std::lround(anchor_bounds.size.height))),
            };
            gtk_popover_set_pointing_to(self->downloads_popover, &rect);
        } else {
            const int win_w = std::max(1, gtk_widget_get_width(GTK_WIDGET(self)));
            GdkRectangle fallback{
                .x = std::max(0, win_w - 64),
                .y = 44,
                .width = 32,
                .height = 1,
            };
            gtk_popover_set_pointing_to(self->downloads_popover, &fallback);
        }
        orion::gtk::clamp_popover_to_window(self->downloads_popover, GTK_WIDGET(self), 8, 10);
        gtk_popover_popup(self->downloads_popover);
    }
}

static GtkPicture*
find_first_picture_descendant(GtkWidget* widget)
{
    if (!widget) return nullptr;
    if (GTK_IS_PICTURE(widget)) {
        return GTK_PICTURE(widget);
    }
    for (GtkWidget* ch = gtk_widget_get_first_child(widget);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (GtkPicture* pic = find_first_picture_descendant(ch)) {
            return pic;
        }
    }
    return nullptr;
}

static GtkWidget*
find_tab_overview_layer(AdwTabOverview* overview)
{
    if (!overview) return nullptr;
    GtkWidget* content_child = adw_tab_overview_get_child(overview);
    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(overview));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (ch == content_child) continue;
        if (gtk_widget_has_css_class(ch, "overview") || ADW_IS_TOOLBAR_VIEW(ch)) {
            return ch;
        }
    }
    return nullptr;
}

static void
sync_tab_overview_thumbnails_recursive(GtkWidget* widget, AdwTabPage* only_page)
{
    if (!widget) return;
    if (g_strcmp0(gtk_widget_get_css_name(widget), "tabthumbnail") == 0) {
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(widget), "page")) {
            AdwTabPage* page = nullptr;
            g_object_get(widget, "page", &page, nullptr);
            if (page) {
                if (!only_page || page == only_page) {
                    GtkWidget* page_child = adw_tab_page_get_child(page);
                    if (page_child && ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) {
                        GdkTexture* tex = orion_webview_tab_container_get_overview_thumbnail(
                            ORION_WEBVIEW_TAB_CONTAINER(page_child));
                        if (tex) {
                            if (GtkPicture* pic = find_first_picture_descendant(widget)) {
                                if (gtk_picture_get_paintable(pic) != GDK_PAINTABLE(tex)) {
                                    gtk_picture_set_paintable(pic, GDK_PAINTABLE(tex));
                                    gtk_picture_set_content_fit(pic, GTK_CONTENT_FIT_COVER);
                                }
                                if (!gtk_widget_get_visible(GTK_WIDGET(pic))) {
                                    gtk_widget_set_visible(GTK_WIDGET(pic), TRUE);
                                }
                                if (GtkWidget* parent = gtk_widget_get_parent(GTK_WIDGET(pic));
                                    parent && GTK_IS_STACK(parent) &&
                                    gtk_stack_get_visible_child(GTK_STACK(parent)) != GTK_WIDGET(pic)) {
                                    gtk_stack_set_visible_child(GTK_STACK(parent), GTK_WIDGET(pic));
                                }
                            }
                        }
                    }
                }
                g_object_unref(page);
            }
        }
        return;
    }

    for (GtkWidget* ch = gtk_widget_get_first_child(widget);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        sync_tab_overview_thumbnails_recursive(ch, only_page);
    }
}

void
main_window_refresh_tab_overview_thumbnails(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->tab_overview) return;
    if (!adw_tab_overview_get_open(self->tab_overview)) return;
    sync_tab_overview_thumbnails_recursive(GTK_WIDGET(self->tab_overview), nullptr);
}

void
main_window_refresh_tab_overview_thumbnail_for_page(MainWindow* self, AdwTabPage* page)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->tab_overview) return;
    if (!adw_tab_overview_get_open(self->tab_overview)) return;
    sync_tab_overview_thumbnails_recursive(GTK_WIDGET(self->tab_overview), page);
}

static void
set_all_tab_containers_overview_mode(AdwTabOverview* overview, gboolean active)
{
    if (!overview) return;
    AdwTabView* tv = adw_tab_overview_get_view(overview);
    if (!tv) return;
    const int n = adw_tab_view_get_n_pages(tv);
    for (int i = 0; i < n; ++i) {
        AdwTabPage* page = adw_tab_view_get_nth_page(tv, i);
        GtkWidget* child = page ? adw_tab_page_get_child(page) : nullptr;
        if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
            orion_webview_tab_container_set_overview_mode(
                ORION_WEBVIEW_TAB_CONTAINER(child), active);
        }
    }
}

static void
cancel_tab_overview_timers(MainWindow* self)
{
    if (self->tab_overview_close_timer_id != 0) {
        g_source_remove(self->tab_overview_close_timer_id);
        self->tab_overview_close_timer_id = 0;
    }
    if (self->tab_overview_open_settle_timer_id != 0) {
        g_source_remove(self->tab_overview_open_settle_timer_id);
        self->tab_overview_open_settle_timer_id = 0;
    }
    if (self->tab_overview_stagger_timer_id != 0) {
        g_source_remove(self->tab_overview_stagger_timer_id);
        self->tab_overview_stagger_timer_id = 0;
    }
}

static bool tab_content_is_empty_start_page(OrionWebviewTabContent* content);

static void
finish_tab_overview_close(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self)) return;
    if (!self->tab_overview_closing) return;
    if (self->tab_overview && adw_tab_overview_get_open(self->tab_overview)) {
        // Overview was reopened before the close animation finished.
        self->tab_overview_closing = FALSE;
        return;
    }

    if (self->tab_overview_close_timer_id != 0) {
        g_source_remove(self->tab_overview_close_timer_id);
        self->tab_overview_close_timer_id = 0;
    }
    self->tab_overview_closing = FALSE;

    if (self->main_toolbar_view) {
        orion_liquid_glass_view_set_overview_transition(self->main_toolbar_view, FALSE);
    }

    // Reveal live WebKitWebViews now that AdwTabOverview's zoom-in spring has landed.
    set_all_tab_containers_overview_mode(self->tab_overview, FALSE);

    // Complete deferred active-tab attachment/wake/color-probe work after animation ends.
    OrionWebviewTabContent* selected_content = nullptr;
    if (self->tab_overview) {
        if (AdwTabView* tv = adw_tab_overview_get_view(self->tab_overview)) {
            if (AdwTabPage* sel = adw_tab_view_get_selected_page(tv)) {
                GtkWidget* child = adw_tab_page_get_child(sel);
                if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                    OrionWebviewTabContent* content =
                        orion_webview_tab_container_ensure_content_attached(
                            ORION_WEBVIEW_TAB_CONTAINER(child));
                    if (content) {
                        selected_content = content;
                        orion_webview_tab_content_mark_active(content);
                        if (orion_webview_tab_content_needs_wake(content)) {
                            orion_webview_tab_content_wake(content);
                        }
                        const bool edit_text_on_page =
                            orion_webview_tab_content_get_edit_text_on_page(content);
                        orion::gtk::set_boolean_action_state(
                            G_ACTION_MAP(self), "edit-text-on-page", edit_text_on_page);
                    }
                }
            }
        }
    }
    main_window_sync_trackpad_gestures(self);

    if (gtk_window_is_active(GTK_WINDOW(self)) &&
        !main_window_is_command_bar_open(self) &&
        !main_window_get_find_bar_visible(self)) {
        OrionWebviewTabContent* content = selected_content ? selected_content : main_window_get_current_tab_content(self);
        const bool wants_address =
            (self->page_content_tabview && orion_webview_tab_view_wants_address_focus(self->page_content_tabview)) ||
            (content && tab_content_is_empty_start_page(content));
        if (wants_address) {
            g_action_group_activate_action(G_ACTION_GROUP(self), "select-address-entry", NULL);
        } else if (content) {
            struct OverviewFocusData {
                orion::gtk::WeakRefWrapper win_weak;
                orion::gtk::WeakRefWrapper content_weak;
            };
            auto* data = new OverviewFocusData{
                orion::gtk::WeakRefWrapper(self),
                orion::gtk::WeakRefWrapper(content),
            };
            g_idle_add_full(
                G_PRIORITY_DEFAULT_IDLE,
                [](gpointer user_data) -> gboolean {
                    auto* d = static_cast<OverviewFocusData*>(user_data);
                    auto win_strong = d->win_weak.lock();
                    auto content_strong = d->content_weak.lock();
                    if (!win_strong || !content_strong) return G_SOURCE_REMOVE;
                    MainWindow* w = MAIN_WINDOW(win_strong.get());
                    OrionWebviewTabContent* c = ORION_WEBVIEW_TAB_CONTENT(content_strong.get());
                    if (w->page_content_tabview &&
                        orion_webview_tab_view_wants_address_focus(w->page_content_tabview)) {
                        return G_SOURCE_REMOVE;
                    }
                    if (gtk_window_is_active(GTK_WINDOW(w)) &&
                        !main_window_is_tab_overview_active_or_closing(w) &&
                        !main_window_is_command_bar_open(w) &&
                        !main_window_get_find_bar_visible(w) &&
                        main_window_get_current_tab_content(w) == c) {
                        main_window_focus_displayed_webview(w);
                    }
                    return G_SOURCE_REMOVE;
                },
                data,
                [](gpointer user_data) { delete static_cast<OverviewFocusData*>(user_data); });
        }
    }
}

static void
on_tab_overview_layer_unmap(GtkWidget* /*widget*/, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    if (!self || !MAIN_IS_WINDOW(self)) return;
    if (self->tab_overview_closing) {
        finish_tab_overview_close(self);
    }
}

struct StaggeredThumbCaptureState {
    GWeakRef window_ref;
    int next_index = 0;
    bool refreshed_selected = false;
};

static void
staggered_thumb_capture_state_free(gpointer data)
{
    auto* st = static_cast<StaggeredThumbCaptureState*>(data);
    g_weak_ref_clear(&st->window_ref);
    delete st;
}

static gboolean
on_tab_overview_staggered_capture_tick(gpointer data)
{
    auto* st = static_cast<StaggeredThumbCaptureState*>(data);
    MainWindow* win = MAIN_WINDOW(g_weak_ref_get(&st->window_ref));
    if (!win) {
        return G_SOURCE_REMOVE;
    }

    if (!win->tab_overview || !adw_tab_overview_get_open(win->tab_overview)) {
        win->tab_overview_stagger_timer_id = 0;
        g_object_unref(win);
        return G_SOURCE_REMOVE;
    }

    AdwTabView* tab_view = adw_tab_overview_get_view(win->tab_overview);
    if (!tab_view) {
        win->tab_overview_stagger_timer_id = 0;
        g_object_unref(win);
        return G_SOURCE_REMOVE;
    }

    // Capture at most ONE missing/selected thumbnail per 90ms slice so the overview stays
    // completely responsive and never launches a parallel WebKit GPU readback storm.
    AdwTabPage* sel = adw_tab_view_get_selected_page(tab_view);
    if (!st->refreshed_selected) {
        st->refreshed_selected = true;
        if (sel) {
            GtkWidget* child = adw_tab_page_get_child(sel);
            if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                orion_webview_tab_container_capture_thumbnail(ORION_WEBVIEW_TAB_CONTAINER(child));
                g_object_unref(win);
                return G_SOURCE_CONTINUE;
            }
        }
    }

    const int count = adw_tab_view_get_n_pages(tab_view);
    while (st->next_index < count) {
        AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, st->next_index++);
        if (page == sel) continue;
        GtkWidget* child = page ? adw_tab_page_get_child(page) : nullptr;
        if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
            OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(child);
            if (orion_webview_tab_container_get_overview_thumbnail(container) == nullptr) {
                orion_webview_tab_container_capture_thumbnail(container);
                g_object_unref(win);
                return G_SOURCE_CONTINUE;
            }
        }
    }

    win->tab_overview_stagger_timer_id = 0;
    g_object_unref(win);
    return G_SOURCE_REMOVE;
}

static void
on_tab_overview_open_notify(AdwTabOverview* overview, GParamSpec* /*pspec*/, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    if (!self || !overview) return;
    const gboolean open = adw_tab_overview_get_open(overview);

    // Lazily watch AdwTabOverview's internal .overview layer so we know the exact frame
    // the close zoom-in spring completes.
    if (!self->tab_overview_layer_watched) {
        if (GtkWidget* layer = find_tab_overview_layer(overview)) {
            self->tab_overview_layer_watched = layer;
            self->tab_overview_layer_unmap_handler_id = g_signal_connect(
                layer, "unmap", G_CALLBACK(on_tab_overview_layer_unmap), self);
        }
    }

    cancel_tab_overview_timers(self);

    if (open) {
        self->tab_overview_closing = FALSE;
        if (self->main_toolbar_view) {
            orion_liquid_glass_view_set_overview_transition(self->main_toolbar_view, TRUE);
        }

        // Switch every tab container to cached 480px textures before the open spring begins
        // so neither AdwTabOverview nor the underlying viewport paints live WebViews mid-zoom.
        set_all_tab_containers_overview_mode(overview, TRUE);

        // Immediately bind already-cached thumbnails (0ms, zero WebKit snapshot IPC during spring).
        main_window_refresh_tab_overview_thumbnails(self);

        auto* idle_weak = g_new0(GWeakRef, 1);
        g_weak_ref_init(idle_weak, self);
        g_idle_add_once([](gpointer data) {
            auto* w = static_cast<GWeakRef*>(data);
            if (MainWindow* win = MAIN_WINDOW(g_weak_ref_get(w))) {
                main_window_refresh_tab_overview_thumbnails(win);
                g_object_unref(win);
            }
            g_weak_ref_clear(w);
            g_free(w);
        }, idle_weak);

        // Once the open spring settles (~340ms), clear the fast-transition hint and gently
        // stagger any missing/fresh thumbnail captures one-at-a-time (90ms spacing).
        self->tab_overview_open_settle_timer_id = g_timeout_add(340, [](gpointer data) -> gboolean {
            MainWindow* win = MAIN_WINDOW(data);
            win->tab_overview_open_settle_timer_id = 0;
            if (win->main_toolbar_view && !win->tab_overview_closing) {
                orion_liquid_glass_view_set_overview_transition(win->main_toolbar_view, FALSE);
            }
            if (win->tab_overview && adw_tab_overview_get_open(win->tab_overview)) {
                auto* st = new StaggeredThumbCaptureState{};
                g_weak_ref_init(&st->window_ref, win);
                win->tab_overview_stagger_timer_id = g_timeout_add_full(
                    G_PRIORITY_LOW,
                    90,
                    on_tab_overview_staggered_capture_tick,
                    st,
                    staggered_thumb_capture_state_free);
            }
            return G_SOURCE_REMOVE;
        }, self);
    } else {
        // Closing Tab Overview (card click, Escape, or pinch-in):
        // Keep overview_mode = TRUE (cached textures) and skip toolbar glass blur throughout
        // the entire zoom-in spring so every frame runs at native display refresh rate.
        self->tab_overview_closing = TRUE;
        if (self->main_toolbar_view) {
            orion_liquid_glass_view_set_overview_transition(self->main_toolbar_view, TRUE);
        }

        // If animations are disabled (layer already unmapped), finish immediately; otherwise
        // finish on the exact .overview unmap frame with a 380ms safety fallback.
        if (self->tab_overview_layer_watched && !gtk_widget_get_mapped(self->tab_overview_layer_watched)) {
            finish_tab_overview_close(self);
        } else {
            self->tab_overview_close_timer_id = g_timeout_add(380, [](gpointer data) -> gboolean {
                MainWindow* win = MAIN_WINDOW(data);
                win->tab_overview_close_timer_id = 0;
                finish_tab_overview_close(win);
                return G_SOURCE_REMOVE;
            }, self);
        }
    }
}

void
main_window_show_tab_overview(MainWindow* self)
{
    gtk_widget_activate_action(GTK_WIDGET(self->tab_overview), "overview.open", NULL);
}

void
main_window_hide_tab_overview(MainWindow* self)
{
    gtk_widget_activate_action(GTK_WIDGET(self->tab_overview), "overview.close", NULL);
}

gboolean
main_window_is_tab_overview_open(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->tab_overview) return FALSE;
    return adw_tab_overview_get_open(self->tab_overview);
}

gboolean
main_window_is_tab_overview_active_or_closing(MainWindow* self)
{
    if (!self || !MAIN_IS_WINDOW(self) || !self->tab_overview) return FALSE;
    return adw_tab_overview_get_open(self->tab_overview) || self->tab_overview_closing;
}

void
main_window_stop_loading_current_tab(MainWindow* self)
{
    orion::TabId tab_id = main_window_get_current_tab_id(self);
    OrionWebviewTabContent* content = main_window_get_orion_webview_tab_content_by_tab_id(self, tab_id);
    if (!content) return;
    orion_webview_tab_content_stop_loading(content);
}

static void
change_zoom(MainWindow* self, int64_t delta, bool reset)
{
    OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
    OrionWebviewTabContent* content = orion_webview_tab_view_get_current_tab_content(view);
    orion_webview_tab_content_change_zoom(content, delta, reset);
}

void
main_window_zoom_in(MainWindow* self)
{
    change_zoom(self, 1, false);
}

void
main_window_zoom_out(MainWindow* self)
{
    change_zoom(self, -1, false);
}

void
main_window_reset_zoom(MainWindow* self)
{
    change_zoom(self, 0, true);
}

void
main_window_update_page_zoom_button(MainWindow* self, int64_t zoom_percent)
{
    GtkButton* button = header_bar_get_page_zoom_button(self->header_bar);
    std::string label = std::to_string(zoom_percent) + "%";
    gtk_button_set_label(button, label.c_str());
    gtk_widget_set_visible(GTK_WIDGET(button), zoom_percent != 100);
}

void
main_window_show_zoom_hud(MainWindow* self, int64_t zoom_percent)
{
    if (self && self->wrapper.trackpad_gestures) {
        self->wrapper.trackpad_gestures->show_zoom_hud(zoom_percent);
    }
}

void
main_window_sync_trackpad_gestures(MainWindow* self)
{
    if (self && self->wrapper.trackpad_gestures) {
        self->wrapper.trackpad_gestures->sync_active_webview();
    }
    main_window_sync_top_bar_extend(self);
    sync_active_webview_top_inset(self);
    main_window_sync_fullscreen_offload(self);
}

void
main_window_set_tab_swipe_progress(MainWindow* self, double progress)
{
    if (!self) return;

    const bool is_reset = (std::fabs(progress) < 0.001);
    const double effective = is_reset ? 0.0 : progress;

    if (self->sidebar && (is_reset || self->sidebar_layout)) {
        sidebar_current_window_tabs_view_set_swipe_progress(self->sidebar, effective);
    }
    if (self->tab_bar && (is_reset || gtk_widget_get_visible(GTK_WIDGET(self->tab_bar)))) {
        tab_bar_set_swipe_progress(self->tab_bar, effective);
    }
    if (self->header_bar) {
        if (TabBar* compact_tab_bar = header_bar_get_compact_page_content_tabbar(self->header_bar);
            compact_tab_bar && (is_reset || gtk_widget_get_visible(GTK_WIDGET(compact_tab_bar))))
        {
            tab_bar_set_swipe_progress(compact_tab_bar, effective);
        }
    }
}

void
main_window_update_popup_blocked_button(MainWindow* self, guint count)
{
    GtkButton* button = header_bar_get_popup_blocked_button(self->header_bar);
    gtk_widget_set_visible(GTK_WIDGET(button), count > 0);
}

orion::PrivateMode
main_window_get_private_mode(MainWindow* self)
{
    return self->private_mode;
}

gboolean
main_window_get_is_borderless(MainWindow* self)
{
    gboolean borderless = FALSE;
    g_object_get(ADW_APPLICATION_WINDOW(self), "fullscreened", &borderless, NULL);
    return borderless;
}

gboolean
main_window_get_is_webkit_fullscreen(MainWindow* self)
{
    return self->webkit_fullscreen;
}

static void
handle_focus_mode_and_fullscreen_motion(MainWindow* win, gdouble /*x*/, gdouble y)
{
    GAction* action = g_action_map_lookup_action(G_ACTION_MAP(win), "toggle-focus-mode");
    g_autoptr(GVariant) focus_state = action ? g_action_get_state(action) : nullptr;
    gboolean is_focus_mode = focus_state ? g_variant_get_boolean(focus_state) : FALSE;
    gboolean is_borderless_window = gtk_window_is_fullscreen(GTK_WINDOW(win));

    GAction* always_show_toolbar_in_fullscreen_action = g_action_map_lookup_action(
        G_ACTION_MAP(win), "always-show-toolbar-in-fullscreen");
    g_autoptr(GVariant) always_show_state = always_show_toolbar_in_fullscreen_action
        ? g_action_get_state(always_show_toolbar_in_fullscreen_action)
        : nullptr;
    gboolean always_show_toolbar_in_fullscreen = always_show_state
        ? g_variant_get_boolean(always_show_state)
        : FALSE;

    if (!is_focus_mode && (win->webkit_fullscreen || !is_borderless_window || always_show_toolbar_in_fullscreen)) {
        return;
    }

    if (win->ui_hidden && y <= 4)
    {
        set_top_bar_visible(win, TRUE);
        win->ui_hidden = FALSE;
    }
    else if (!win->ui_hidden && !win->toolbar_revealed_for_address_focus && y >= gtk_widget_get_height(GTK_WIDGET(win->tab_bar)) 
                + gtk_widget_get_height(GTK_WIDGET(win->header_bar))
                + gtk_widget_get_height(GTK_WIDGET(win->bookmarks_bar))
                + 10)
    {
        set_top_bar_visible(win, FALSE);
        win->ui_hidden = TRUE;
    }
}

static void
handle_auto_show_sidebar_motion(MainWindow* self, gdouble x, gdouble y)
{
    gboolean auto_show_sidebar = main_window_get_auto_show_sidebar_in_current_screen_mode(self);
    if (!auto_show_sidebar) return;

    gboolean show_sidebar = adw_overlay_split_view_get_show_sidebar(self->overlay_split_view);

    if (!show_sidebar && x <= 10) // on Mac, this condition is basically x == 0
    {
        change_sidebar_visibility(self, TRUE);
    }
    else if (show_sidebar && x >= gtk_widget_get_width(GTK_WIDGET(self->sidebar)) + 10)
    {
        change_sidebar_visibility(self, FALSE);
    }
}

static void 
motion_evaluator(GtkEventControllerMotion* self, gdouble x, gdouble y, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(user_data);
    handle_focus_mode_and_fullscreen_motion(win, x, y);
    handle_auto_show_sidebar_motion(win, x, y);
}

static char*
get_window_id_label(MainWindow* win, int64_t id)
{
    return g_strdup_printf("%li", id);
}

// The cb callback is called after the window is asynchronously focused.
void
main_window_focus(MainWindow* win, std::function<void()> cb)
{
    orion::gtk::WeakRefWrapper win_weak(win);

    // This has to be done asynchronously because it would not work if there is still
    // some popover open (eg., a popover menu). Also, async() and async_after(0ms)
    // may still not work properly, so we use a small non-zero delay. Even using
    // g_idle_add() is not reliable in some cases unfortunately. Theoretically,
    // we can react to "closed" signal of a potential popover menu being open.
    global_core_api->async_after(std::chrono::milliseconds{50}, [win_weak,cb=std::move(cb)]{
        auto win_ptr = win_weak.lock();
        if (!win_ptr) return;
        MainWindow* win = MAIN_WINDOW(win_ptr.get());
        
        gtk_window_present(GTK_WINDOW(win));
        if (cb) {
            cb();
        }
    });
}

static void
on_active_changed(GObject* object, GParamSpec* pspec, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(object);
    if (!self->is_active && gtk_window_is_active(GTK_WINDOW(self))) {
        // window got focus
        orion::log_verbose("on_active_changed: got focus: profile_id=%lld window_id=%lld",
            self->wrapper.profile_id, self->wrapper.window_id, gtk_window_is_active(GTK_WINDOW(self))
        );
        self->is_active = TRUE;

        if (self->pending_focus_webview_on_activate) {
            self->pending_focus_webview_on_activate = FALSE;
            main_window_focus_page_content_for_navigation(self);
        } else if (self->initial_address_focus_pending) {
            main_window_schedule_initial_address_focus(self);
        }

        OrionApp* app = ORION_APP(gtk_window_get_application(GTK_WINDOW(self)));
        orion_app_update_theme(app, self->wrapper.profile_id);

        orion::SetSelectedWindowIdQuery query{};
        query.profile_id = self->wrapper.profile_id;
        query.window_id = self->wrapper.window_id;
        orion::log_verbose("main_window: on_active_changed: set_selected_window_id(%lld)",
            self->wrapper.window_id.value
        );
        global_core_api->set_selected_window_id(query, orion::Cb<orion::Error>{[](orion::Error err){
            VERIFY_LOG(err);
        }});
    } else {
        // window lost focus
        self->is_active = FALSE;
    }
}

static void
on_maximized_changed(GObject* object, GParamSpec* pspec, gpointer user_data)
{
    GtkWindow* window = GTK_WINDOW(object);
    gboolean maximized = gtk_window_is_maximized(window);
    orion::log_verbose("on_maximized_changed: maximized=%d", maximized);
    MainWindow* main_window = MAIN_WINDOW(window);
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);

    // Persist the maximized state in the current profile
    global_core_api->set_setting(profile_id, orion::settings::appearance::start_maximized, maximized,
        [](orion::SetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
        });
}

void
main_window_switch_to_previous_tab(MainWindow* win)
{
    OrionWebviewTabView* otv = main_window_get_webview_tab_view(win);
    AdwTabView* view = otv ? orion_webview_tab_view_get_actual_view(otv) : nullptr;
    if (!view) return;
    int len = adw_tab_view_get_n_pages(view);
    if (len <= 1) return;
    AdwTabPage* page = adw_tab_view_get_selected_page(view);
    if (!page) return;
    if(adw_tab_view_get_page_position(view, page) == 0)
    {
        adw_tab_view_set_selected_page(view, adw_tab_view_get_nth_page(view, len-1));
    }
    else
    {
        adw_tab_view_select_previous_page(view);
    }
}

void
main_window_switch_to_next_tab(MainWindow* win)
{
    OrionWebviewTabView* otv = main_window_get_webview_tab_view(win);
    AdwTabView* view = otv ? orion_webview_tab_view_get_actual_view(otv) : nullptr;
    if (!view) return;
    int len = adw_tab_view_get_n_pages(view);
    if (len <= 1) return;
    AdwTabPage* page = adw_tab_view_get_selected_page(view);
    if (!page) return;
    if(adw_tab_view_get_page_position(view, page) == len-1)
    {
        adw_tab_view_set_selected_page(view, adw_tab_view_get_nth_page(view, 0));
    }
    else
    {
        adw_tab_view_select_next_page(view);
    }
}

void
main_window_switch_to_tab(MainWindow* win, orion::TabDto tab)
{
    AdwTabView* view = orion_webview_tab_view_get_actual_view(main_window_get_webview_tab_view(win));
    int64_t n_pages = adw_tab_view_get_n_pages(view);
    if (tab.index < 0 || tab.index >= n_pages) {
        orion::log_warning("main_window_switch_to_tab: invalid tab index %d (n_pages=%lld) in tab id %lld",
            tab.index, n_pages, tab.id.value
        );
        return;
    }
    adw_tab_view_set_selected_page(view, adw_tab_view_get_nth_page(view, (int)tab.index));
    if (win->sidebar_glass) {
        orion_wallpaper_glass_invalidate_content_reflection(win->sidebar_glass);
    }
}

void
main_window_show_next_tab_accel(MainWindow* win)
{
    GAction* action = g_action_map_lookup_action(G_ACTION_MAP(win), "show-tab-switcher");
    GVariant* state = g_action_get_state(action);
    defer([state]{ g_variant_unref(state); });
    if(g_variant_get_boolean(state) && tab_switcher_is_ctrl_pressed(win->tab_switcher))
    {
        if (!gtk_widget_get_visible(GTK_WIDGET(win->tab_switcher))) {
            tab_switcher_prepare_for_show(win->tab_switcher);
            main_window_show_tab_switcher(win);
        }
        tab_switcher_select_next_tab(win->tab_switcher);
    }
    else
    {
        main_window_switch_to_next_tab(win);
    }
}

void
main_window_show_previous_tab_accel(MainWindow* win)
{
    GAction* action = g_action_map_lookup_action(G_ACTION_MAP(win), "show-tab-switcher");
    GVariant* state = g_action_get_state(action);
    defer([state]{ g_variant_unref(state); });
    if(g_variant_get_boolean(state) && tab_switcher_is_ctrl_pressed(win->tab_switcher))
    {
        if (!gtk_widget_get_visible(GTK_WIDGET(win->tab_switcher))) {
            tab_switcher_prepare_for_show(win->tab_switcher);
            main_window_show_tab_switcher(win);
        }
        tab_switcher_select_prev_tab(win->tab_switcher);
    }
    else
    {
        main_window_switch_to_previous_tab(win);
    }
}

void
main_window_show_tab_switcher(MainWindow* win)
{
    GAction* action = g_action_map_lookup_action(G_ACTION_MAP(win), "show-tab-switcher");
    GVariant* state = g_action_get_state(action);
    defer([state]{ g_variant_unref(state); });
    if(g_variant_get_boolean(state))
    {
        gtk_widget_set_visible(GTK_WIDGET(win->tab_switcher), true);
    }
}

// Workaround for Adwaita bug where pinned tabs are not shown correctly in tab bar.
// If there are any pinned pages, then after calling Adwaita's adw_tab_bar_set_view(),
// all unpinned pages will be shown in reverse order in the tab bar. To workaround this,
// we temporarily unpin all pinned pages, call adw_tab_bar_set_view(), and then re-pin
// the pinned pages back.
// static void
// fixed_adw_tab_bar_set_view(AdwTabBar* tab_bar, AdwTabView* tab_view)
// {
//     // temporarily unpin all pinned pages
//     int n_pages = adw_tab_view_get_n_pages(tab_view);
//     std::vector<AdwTabPage*> pinned_pages;
//     for (int i = 0; i < n_pages; i++) {
//         AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
//         if (adw_tab_page_get_pinned(page)) {
//             pinned_pages.push_back(page);
//         }
//         adw_tab_view_set_page_pinned(tab_view, adw_tab_view_get_nth_page(tab_view, i), FALSE);
//     }

//     // this is where the bug happens if there are pinned pages
//     adw_tab_bar_set_view(tab_bar, tab_view);

//     // re-pin the pinned pages
//     for (auto page : pinned_pages) {
//         adw_tab_view_set_page_pinned(tab_view, page, TRUE);
//     }
// }

static gboolean
title_binding_transform_to(GBinding* binding, const GValue* from, GValue* to, gpointer user_data)
{
    const char* tab_title = g_value_get_string(from);
    MainWindow* win = MAIN_WINDOW(user_data);

    // If Settings dialog is open, show "Settings — Cirrus"
    if (win && win->settings_dialog_open) {
        std::string settings_title = std::string("Settings — ") + std::string(_("Cirrus"));
        g_value_set_string(to, settings_title.c_str());
        return true;
    }

    std::string title = std::string(_("Cirrus"));
    if (tab_title && tab_title[0] != '\0') {
        title = std::string(tab_title) + " — " + std::string(_("Cirrus"));
    }
    g_value_set_string(to, title.c_str());
    return true;
}

static void notify_uri(MainWindow* self) { g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_URI]); }
static void notify_tls_status(MainWindow* self) { g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_TLS_STATUS]); }
static void notify_back_list(MainWindow* self) { g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_BACK_LIST]); }
static void notify_forward_list(MainWindow* self) { g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_FORWARD_LIST]); }

static void
main_window_set_actual_tab_view(MainWindow* self, OrionWebviewTabView* tab_view)
{
    if(self->page_content_tabview)
    {
        g_signal_handlers_disconnect_by_func(self->page_content_tabview, (gpointer)notify_uri, self);
    }
    self->page_content_tabview = tab_view;
    AdwTabView* actual_tab_view = orion_webview_tab_view_get_actual_view(self->page_content_tabview);
    TabBar* tab_bar = APP_TAB_BAR(header_bar_get_compact_page_content_tabbar(self->header_bar));

    tab_bar_set_tab_view(tab_bar, self->page_content_tabview);
    tab_bar_set_tab_view(self->tab_bar, self->page_content_tabview);
    adw_tab_overview_set_view(self->tab_overview, actual_tab_view);
    tab_switcher_set_tab_view(self->tab_switcher, actual_tab_view);
    sidebar_setup_tabs_lists(self->sidebar, self->page_content_tabview);

    orion_webview_tab_view_set_back_button(self->page_content_tabview, header_bar_get_back_button(self->header_bar));
    orion_webview_tab_view_set_forward_button(self->page_content_tabview, header_bar_get_forward_button(self->header_bar));
    orion_webview_tab_view_set_reload_button(self->page_content_tabview, header_bar_get_reload_page_button(self->header_bar));

    if(self->tab_view_title_binding)
    {
        g_clear_object(&self->tab_view_title_binding);
    }
    self->tab_view_title_binding = g_object_bind_property_full(
        tab_view, "title", self, "title",
        G_BINDING_SYNC_CREATE,
        title_binding_transform_to,
        NULL, /* transform_from */
        self, /* user_data passed to transform */
        NULL /* destroy_notify */);

    // Sidebar layout: the top strip shows the page title (the address bar is in the sidebar)
    if(self->page_title_binding)
    {
        g_clear_object(&self->page_title_binding);
    }
    self->page_title_binding = g_object_bind_property(
        tab_view, "title", header_bar_get_page_title_label(self->header_bar), "label", G_BINDING_SYNC_CREATE);

    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_TAB_VIEW]);

    g_signal_connect_object(tab_view, "notify::uri", G_CALLBACK(notify_uri), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(tab_view, "notify::tls-status", G_CALLBACK(notify_tls_status), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(tab_view, "notify::back_list", G_CALLBACK(notify_back_list), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(tab_view, "notify::forward-list", G_CALLBACK(notify_forward_list), self, G_CONNECT_SWAPPED);
    notify_uri(self);
    notify_tls_status(self);
    notify_back_list(self);
    notify_forward_list(self);
}

void
main_window_set_settings_dialog_open(MainWindow* self, gboolean open)
{
    if (!self) return;
    self->settings_dialog_open = open;
    if (open) {
        std::string settings_title = std::string("Settings — ") + std::string(_("Cirrus"));
        gtk_window_set_title(GTK_WINDOW(self), settings_title.c_str());
    } else {
        // restore title from the active tab
        // compute title from current tab and set it directly to ensure immediate update
        OrionWebviewTabView* view = main_window_get_webview_tab_view(self);
        const char* tab_title = NULL;
        if (view) tab_title = orion_webview_tab_view_get_title(view);

        std::string title = std::string(_("Cirrus"));
        if (tab_title && tab_title[0] != '\0') {
            // strip existing suffixes to avoid duplication
            std::string base = std::string(tab_title);
            const std::vector<std::string> suffixes = {
                " — Cirrus", " - Cirrus", " \u2014 Cirrus",
                " — Dew", " - Dew", " \u2014 Dew",
                " — Orion", " - Orion", " \u2014 Orion"
            };
            for (const auto& suf : suffixes) {
                if (base.size() > suf.size() && base.compare(base.size() - suf.size(), suf.size(), suf) == 0) {
                    base = base.substr(0, base.size() - suf.size());
                    break;
                }
            }
            while (!base.empty() && base.back() == ' ') base.pop_back();
            if (!base.empty()) title = base + " — " + std::string(_("Cirrus"));
        }
        gtk_window_set_title(GTK_WINDOW(self), title.c_str());
    }
}

// Called when switching between Tab Groups (saved windows) in-place (in the same main window).
// Note that it hides the old tab view and shows the new one, it does not destroy anything,
// so "unmap" signal is emitted for the old tab view. In this mode, the old tab views still
// consume memory and other resources - this can be improved in the future if needed.
OrionWebviewTabView*
main_window_set_current_tab_view_by_window_id(MainWindow* self, orion::WindowId window_id, bool load_from_backend)
{
    OrionWebviewTabView* tab_view = nullptr;
    bool creating_new = false;
    
    // hide the old tab view
    if (self->page_content_tabview) {
        orion::log_verbose("main_window_set_current_tab_view_by_window_id: hiding old tab view %p",
            self->page_content_tabview
        );
        gtk_widget_set_visible(GTK_WIDGET(self->page_content_tabview), FALSE);
    }

    auto it = self->wrapper.tab_view_map->find(window_id);

    if (it == self->wrapper.tab_view_map->end()) {
        orion::log_verbose("main_window_set_current_tab_view_by_window_id: creating new tab view with window_id %lld",
            window_id.value
        );
        creating_new = true;

        // visible by default
        tab_view = orion_webview_tab_view_new();
        gtk_box_append(self->page_tabview_box, GTK_WIDGET(tab_view));

        self->wrapper.tab_view_map->insert({window_id, g_object_ref(tab_view)}); // we hold a reference in the map

        orion::log_verbose("tab_view_map: new tab view %p with window_id %lld created (total %zu tab views in map)",
            tab_view, window_id.value, self->wrapper.tab_view_map->size()
        );
    } else {
        orion::log_verbose(
            "main_window_set_current_tab_view_by_window_id: switching to existing tab view with window_id %lld",
            window_id.value
        );

        // When switching tab views, we want to still keep the old tab view in the widget hierarchy
        // (but hidden) so that its children still can find their corresponding main window calling
        // gtk_widget_get_root() or similar functions. Also, we do not need to ref/unref the tab views
        // to manage their lifetimes properly, since they are all children of page_tabview_box.

        // show the new tab view
        orion::log_verbose(
            "main_window_set_current_tab_view_by_window_id: showing existing tab view %p with window_id %lld",
            it->second, window_id.value
        );
        gtk_widget_set_visible(GTK_WIDGET(it->second), TRUE);

        tab_view = it->second;
    }

    main_window_set_actual_tab_view(self, tab_view);

    if (creating_new && load_from_backend) {
        // load the new tab view from backend
        orion::gtk::WeakRefWrapper self_weak(self);

        if(self->wrapper.done_cb)
        {
            auto* cb_ptr = self->wrapper.done_cb.release();
            auto handler = [self_weak, cb = std::move(*cb_ptr)](void*){
                auto self_strong = self_weak.lock();
                if(self_strong) {
                    MainWindow* win = MAIN_WINDOW(self_strong.get());
                    win->initial_tabs_loaded = TRUE;
                    cb(win);
                    if (GtkApplication* gtk_app = gtk_window_get_application(GTK_WINDOW(win))) {
                        orion_app_handle_window_loaded(ORION_APP(gtk_app), win);
                    }
                    if (win->initial_address_focus_pending) {
                        main_window_schedule_initial_address_focus(win);
                    }
                }
            };
            delete cb_ptr;

            orion_webview_tab_view_load_from_backend(
                tab_view,
                window_id,
                main_window_get_current_profile_id(self),
                std::move(handler),
                NULL
            );
        }
        else
        {
            auto handler = [self_weak](void*){
                auto self_strong = self_weak.lock();
                if(self_strong) {
                    MainWindow* win = MAIN_WINDOW(self_strong.get());
                    win->initial_tabs_loaded = TRUE;
                    if (GtkApplication* gtk_app = gtk_window_get_application(GTK_WINDOW(win))) {
                        orion_app_handle_window_loaded(ORION_APP(gtk_app), win);
                    }
                    if (win->initial_address_focus_pending) {
                        main_window_schedule_initial_address_focus(win);
                    }
                }
            };

            orion_webview_tab_view_load_from_backend(
                tab_view,
                window_id,
                main_window_get_current_profile_id(self),
                std::move(handler),
                NULL
            );
        }
    }

    if(self->tab_bar)
    {
        tab_bar_set_tab_view(self->tab_bar, tab_view);
    }
    return tab_view;
}

void
main_window_autoselect_next_created_tab_with_id(MainWindow* win, orion::TabId id)
{
    orion_webview_tab_view_select_next_created_tab_with_id(main_window_get_webview_tab_view(win), id);
}

void
main_window_reload_tab_by_tab_id(MainWindow* win, orion::TabId id)
{
    orion::gtk::WeakRefWrapper win_weak(win);

    // Just to check the existence of the tab
    global_core_api->get_tabs({id}, [win_weak,id](orion::GetTabsReply reply){
        VERIFY_LOG(reply.err);
        if (reply.tabs.empty()) return;

        auto win_strong = win_weak.lock();
        if (!win_strong) return;
        MainWindow* win = MAIN_WINDOW(win_strong.get());

        AdwTabView* view = orion_webview_tab_view_get_actual_view(main_window_get_webview_tab_view(win));
    
        int len = adw_tab_view_get_n_pages(view);
        for(int i = 0; i<len; i++)
        {
            AdwTabPage* page = adw_tab_view_get_nth_page(view, i);
            OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
            if(orion_webview_tab_container_get_id(container) == id)
            {
                OrionWebviewTabContent* content = orion_webview_tab_container_ensure_content_attached(container);
                if(content)
                {
                    orion_webview_tab_content_reload(content);
                }

                // unsuspend the tab if it was suspended
                orion::UpdateTabQuery query{
                    .id = id,
                    .is_suspended = false,
                    .update_is_suspended = true,
                };
                global_core_api->update_tab(query, [](orion::Error err){
                    VERIFY_LOG(err);
                });
                break;
            }
        }
    });
}

void
main_window_reload_current_tab_bypass_cache(MainWindow* self)
{
    orion::TabId tab_id = main_window_get_current_tab_id(self);
    OrionWebviewTabContainer* container = main_window_get_orion_webview_tab_container_by_tab_id(self, tab_id);
    if (!container) return;
    OrionWebviewTabContent* content = orion_webview_tab_container_ensure_content_attached(container);
    if (!content) return;
    orion_webview_tab_content_reload_bypass_cache(content);

    orion::UpdateTabQuery query{
        .id = tab_id,
        .is_suspended = false,
        .update_is_suspended = true,
    };
    global_core_api->update_tab(query, [](orion::Error err){
        VERIFY_LOG(err);
    });
}

void
main_window_reload_all_tabs(MainWindow* self)
{
    orion::GetTabIdsQuery query{
        .window_id = self->wrapper.window_id,
    };
    global_core_api->get_tab_ids(query, [self](orion::GetTabIdsReply reply){
        VERIFY_LOG(reply.err);
        for (const auto& tab_id : reply.ids) {
            main_window_reload_tab_by_tab_id(self, tab_id);
        }
    });
}

void
main_window_update_enable_compatibility_mode_action_state(MainWindow* self, std::string website)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(self);
    orion::gtk::WeakRefWrapper self_weak(self);

    orion::log_verbose(
        "main_window_update_enable_compatibility_mode_action_state: website=%s",
        website.c_str());

    global_core_api->get_setting_for_website_or_default(
        orion::GetSettingForWebsiteOrDefaultQuery{
            .profile_id = profile_id,
            .website = website,
            .key_name = orion::settings::website::specific::enable_compatibility_mode.key_name(),
        },
        [self_weak](orion::GetSettingForWebsiteOrDefaultReply reply){
            VERIFY_LOG(reply.err);

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            bool enabled{};
            VERIFY_LOG(orion::settings::unmarshal_value(reply.value, &enabled));
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "enable-compatibility-mode");
            g_action_change_state(action, g_variant_new_boolean(enabled));
        }
    );
}

void
main_window_on_current_website_change(MainWindow* self)
{
    std::string website = main_window_get_current_website(self);
    if (self->wrapper.current_website == website) {
        // Nothing has changed
        return;
    }
    orion::log_verbose(
        "main_window_on_current_website_change: old_website=%s new_website=%s",
        self->wrapper.current_website.c_str(), website.c_str()
    );
    self->wrapper.current_website = website;

    main_window_restore_active_edge_backgrounds(self);
    main_window_update_enable_compatibility_mode_action_state(self, website);
    if (self->sidebar_glass) {
        orion_wallpaper_glass_invalidate_content_reflection(self->sidebar_glass);
    }
    
    // orion::gtk::WeakRefWrapper self_weak(self);

    // orion::GetSettingForWebsiteOrDefaultQuery query{
    //     .profile_id = self->wrapper.profile_id,
    //     .website = website,
    //     .key_name = orion::settings::website::specific::enable_reader_mode.key_name(),
    // };

    // global_core_api->get_setting_for_website_or_default(query,
    // [self_weak](orion::GetSettingForWebsiteOrDefaultReply reply){
    //     VERIFY_LOG(reply.err);
    //     auto self_strong = self_weak.lock();
    //     if (!self_strong) return;
    //     MainWindow* self = MAIN_WINDOW(self_strong.get());

    //     orion::settings::ReaderModeWebsiteSetting setting{};
    //     VERIFY_LOG(orion::settings::unmarshal_value(reply.value, &setting));
    //     bool enabled{};
    //     if (setting == orion::settings::ReaderModeWebsiteSetting::on) {
    //         enabled = true;
    //     } else if (setting == orion::settings::ReaderModeWebsiteSetting::off) {
    //         enabled = false;
    //     } else {
    //         orion::log_warning(
    //             "main_window_on_current_website_change: unexpected ReaderModeWebsiteSetting value %d",
    //             static_cast<int>(setting)
    //         );
    //         enabled = false;
    //     }
        
    //     GAction* action = g_action_map_lookup_action(G_ACTION_MAP(self), "toggle-reader");
    //     if (action) {
    //         g_action_change_state(action, g_variant_new_boolean(enabled));
    //     }
    // });
}

#if ENABLE_ITP_SUMMARY
static void
get_itp_summary_ready_cb(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    WebKitNetworkSession* network_session = WEBKIT_NETWORK_SESSION(source_object);
    GError* error = NULL;
    GList* summary_list = webkit_network_session_get_itp_summary_finish(network_session, res, &error);
    if (error) {
        orion::log_warning("get_itp_summary_ready_cb: failed to get ITP summary: %s", error->message);
        g_error_free(error);
        return;
    }
    defer([summary_list]{ g_list_free(summary_list); }); // can be called even on NULL

    if (!summary_list) {
        orion::log_info("get_itp_summary_ready_cb: ITP summary is empty");
        return;
    }
    
    for (GList* sl = summary_list; sl != NULL; sl = sl->next) {
        // There is no smart cast macro defined for boxed types like WebKitITPThirdParty, use static_cast
        auto third_party = static_cast<WebKitITPThirdParty*>(sl->data);
        defer([third_party]{ webkit_itp_third_party_unref(third_party); });

        const char* domain_third = webkit_itp_third_party_get_domain(third_party);
        GList* first_parties = webkit_itp_third_party_get_first_parties(third_party); // must not free this list

        for (GList* fp = first_parties; fp != NULL; fp = fp->next) {
            auto first_party = static_cast<WebKitITPFirstParty*>(fp->data); // do not unref this pointer
            const char* domain_first = webkit_itp_first_party_get_domain(first_party);
            gboolean access_allowed = webkit_itp_first_party_get_website_data_access_allowed(first_party);
            GDateTime* last_update_time = webkit_itp_first_party_get_last_update_time(first_party);
            orion::log_info(
                "get_itp_summary_ready_cb: domain_third=%s domain_first=%s access_allowed=%d last_update_time=%lld",
                domain_third, domain_first, access_allowed, g_date_time_to_unix(last_update_time)
            );
        }
    }
}
#endif // ENABLE_ITP_SUMMARY

static void
main_window_setup_kagi_service(MainWindow* self)
{
    self->wrapper.kagi_service =
        orion_app_get_or_create_kagi_service(
            *self->wrapper.profile_world);

    self->wrapper.kagi_service->get_or_create_kagi_client_id([](std::string, orion::Error err){
        VERIFY_LOG(err);
        orion::log_verbose("Kagi client ID is available");
    });

    self->wrapper.kagi_service->set_onboarding_status(orion::KagiService::OnboardingStatus::pending);
    self->wrapper.kagi_service->try_kagi_search_onboarding([](orion::Error err){
        VERIFY_LOG(err);
    });
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

static WebKitUserScript*
main_window_construct_reader_template_script(MainWindow* self)
{
    GError* err = NULL;
    std::string desktop_scroller;
    {
        GBytes* desktop_scroller_bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/scripts/desktop_scroller.js", G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
        if(err)
        {
            orion::log_error("%s", err->message);
            g_error_free(err);
            return NULL;
        }
        defer([desktop_scroller_bytes]{ g_bytes_unref(desktop_scroller_bytes); });

        gsize len = 0;
        const char* bytes_data = static_cast<const char*>(g_bytes_get_data(desktop_scroller_bytes, &len));
        std::string_view desktop_scroller_template(bytes_data, len);
        orion::str::PlaceholderMap desktop_scroller_dict = {
            {"READER-BODY-CLICK-EVENT", "window.webkit.messageHandlers.readerMode.postMessage([\"bodyClicked\"]);"}
        };
        desktop_scroller = orion::str::parse_string_prepend_append_and_replace_placeholders(desktop_scroller_template, "", "", desktop_scroller_dict, false);
    }

    GBytes* bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/scripts/reader_template_script.js",
        G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
    if(err)
    {
        orion::log_error("%s", err->message);
        g_error_free(err);
        return NULL;
    }

    defer([bytes]{ g_bytes_unref(bytes); });
    gsize len = 0;
    const char* bytes_data = static_cast<const char*>(g_bytes_get_data(bytes, &len));
    std::string_view template_str(bytes_data, len);

    orion::str::PlaceholderMap map = {
        {"READER-FONTSIZE-INDEX", std::to_string(orion::gtk::get_int64_action_state(G_ACTION_MAP(self), "reader-mode-font-size-index"))},
        {"READER-SCRIPT-1", R"(
                document.getElementById('h1-title').style.color = reader.bodyFontColor();
                document.getElementsByClassName('metadata singleline')[0].style.color = reader.bodyFontColor();
                document.querySelectorAll("table").forEach(item => item.style.color = reader.bodyFontColor());
                document.getElementById("article").querySelectorAll(".page, .metadata a[href]").forEach(item => item.style.color = reader.bodyFontColor());
            )"},
        {"READER-SCRIPT-2", R"(
                var figures = document.getElementsByTagName('figure');
                for (var i = 0; i < figures.length; i++) {
                    figures[i].style.fontFamily = document.body.style.fontFamily;
                }
            )"},
        {"READER-SCRIPT-3", R"(
                var figures = document.getElementsByTagName('figure');
                for (var i = 0; i < figures.length; i++) {
                    figures[i].style.textAlign = document.body.style.textAlign;
                }
            )"},
        {"READER-TEXT-INITIAL-OFFSET", "window.textForInitialOffset"},
        {"READER-TECHCRUNCH-CONDITION", "window.location.host.endsWith('techcrunch.com')"},
        {"READER-BODY-CLICK-EVENT", "window.webkit.messageHandlers.readerMode.postMessage([\"bodyClicked\"]);"},
        {"READER-SCRIPT-4", orion::reader_mode_width_script(orion::gtk::get_int64_action_state(G_ACTION_MAP(self), "reader-mode-document-width"))},
        {"DESKTOP-SCROLLER-SCRIPT", desktop_scroller},
    };

    std::string script_string = orion::str::parse_string_prepend_append_and_replace_placeholders(template_str, "", "", map, false);

    return webkit_user_script_new_for_world(script_string.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END, READABILITY_SCRIPT_WORLD, NULL, NULL);
}

static void
main_window_notify_reader_script_data(GAction* action, GParamSpec* pspec, MainWindow* self)
{
    g_clear_pointer(&self->reader_template_script, webkit_user_script_unref);
    self->reader_template_script = main_window_construct_reader_template_script(self);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_READER_TEMPLATE_SCRIPT]);
}

WebKitUserScript*
main_window_get_reader_template_script(MainWindow* self)
{
    if(!self->reader_template_script)
    {
        self->reader_template_script = main_window_construct_reader_template_script(self);
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_READER_TEMPLATE_SCRIPT]);
        GAction* font_size_index_action = g_action_map_lookup_action(G_ACTION_MAP(self), "reader-mode-font-size-index");
        GAction* document_width_action = g_action_map_lookup_action(G_ACTION_MAP(self), "reader-mode-document-width");
        g_signal_connect(font_size_index_action, "notify::state", G_CALLBACK(main_window_notify_reader_script_data), self);
        g_signal_connect(document_width_action, "notify::state", G_CALLBACK(main_window_notify_reader_script_data), self);
    }
    return self->reader_template_script;
}

void
main_window_apply_webview_edge_backgrounds(
    MainWindow* self,
    WebKitWebView* webview,
    const GdkRGBA* top_bg,
    const GdkRGBA* bottom_bg,
    const GdkRGBA* side_bg,
    gboolean has_edge_state,
    gboolean at_top,
    gboolean at_bottom,
    gboolean y_blocked)
{
    if (!self || !MAIN_IS_WINDOW(self) || !webview) {
        return;
    }
    OrionWebviewTabContent* content = main_window_get_current_tab_content(self);
    if (!content || orion_webview_tab_content_is_on_custom_widget(content)) {
        return;
    }
    if (orion_webview_tab_content_get_displayed_webview(content) != webview) {
        return;
    }
    if (self->main_toolbar_view) {
        if (top_bg) {
            orion_liquid_glass_view_set_bar_background(self->main_toolbar_view, top_bg);
        }
        if (top_bg || bottom_bg || side_bg) {
            orion_liquid_glass_view_set_overscroll_edge_backgrounds(
                self->main_toolbar_view, top_bg, bottom_bg, side_bg);
        }
    }
    if (has_edge_state && self->wrapper.trackpad_gestures) {
        self->wrapper.trackpad_gestures->update_passive_edge_state(
            webview,
            at_top != FALSE,
            at_bottom != FALSE,
            y_blocked != FALSE);
    }
}

void
main_window_apply_webview_bar_background(MainWindow* self, WebKitWebView* webview, const GdkRGBA* bg)
{
    main_window_apply_webview_edge_backgrounds(
        self, webview, bg, bg, bg, FALSE, FALSE, FALSE, FALSE);
}
#endif

static bool
widget_is_editable_or_overlay_input(GtkWidget* widget)
{
    for (GtkWidget* w = widget; w != nullptr; w = gtk_widget_get_parent(w)) {
        if (GTK_IS_EDITABLE(w) || GTK_IS_TEXT(w) || GTK_IS_TEXT_VIEW(w) ||
            GTK_IS_POPOVER(w) || ADW_IS_DIALOG(w)) {
            return true;
        }
    }
    return false;
}

static bool
tab_content_is_empty_start_page(OrionWebviewTabContent* content)
{
    if (!content) return false;
    std::string uri = orion_webview_tab_content_get_uri(content).to_string();
    return uri.empty() ||
           uri == "about:blank" ||
           uri == "orion://newtab" ||
           uri == "orion://newtab/";
}

static gboolean
key_pressed_cb(GtkEventControllerKey* controller, guint keyval, guint /*keycode*/, GdkModifierType state, gpointer /*user_data*/)
{
    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
    MainWindow* win = orion::gtk::get_root_main_window(widget);
    if (!win) {
        return FALSE;
    }

    if (keyval == GDK_KEY_Escape) {
        orion::log_verbose("orion_webkit_webview: escape key pressed");
        if (win->webkit_fullscreen) {
            // Leave webkit fullscreen
            OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
            
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
            WebKitWebView* webview = orion_webview_tab_content_get_webview(content);
            orion_webkit_webview_leave_webkit_fullscreen(ORION_WEBKIT_WEBVIEW(webview));
#endif
        }
        return FALSE;
    }

    // Type-to-focus on empty / Start Page tabs: if no text field, popover, dialog, or
    // command bar is active and the user starts typing a printable character, automatically
    // focus the address bar and insert that character.
    const GdkModifierType shortcut_mods = static_cast<GdkModifierType>(
        GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK | GDK_HYPER_MASK);
    if ((state & shortcut_mods) != 0 ||
        win->webkit_fullscreen ||
        main_window_is_command_bar_open(win) ||
        (win->tab_overview && adw_tab_overview_get_open(win->tab_overview)) ||
        main_window_is_tab_overview_active_or_closing(win) ||
        (win->tab_switcher && gtk_widget_get_visible(GTK_WIDGET(win->tab_switcher)))) {
        return FALSE;
    }

    gunichar ch = gdk_keyval_to_unicode(keyval);
    if (ch == 0 || !g_unichar_isgraph(ch)) {
        return FALSE;
    }

    GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(win));
    if (widget_is_editable_or_overlay_input(focus)) {
        return FALSE;
    }

    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!tab_content_is_empty_start_page(content)) {
        return FALSE;
    }

    GtkEntry* address_entry = win->header_bar ? header_bar_get_address_entry(win->header_bar) : nullptr;
    if (!address_entry || !ORION_IS_ADDRESS_ENTRY(address_entry) ||
        !gtk_widget_get_mapped(GTK_WIDGET(address_entry))) {
        return FALSE;
    }

    char utf8[8] = {};
    int len = g_unichar_to_utf8(ch, utf8);
    if (len <= 0) {
        return FALSE;
    }
    utf8[len] = '\0';
    orion_address_entry_focus_and_type(ORION_ADDRESS_ENTRY(address_entry), utf8);
    return TRUE;
}

// profile_id and window_id of main window are already set here, but
// note that when gtk_widget_init_template() is called, each child widget
// is not a descendant of the main window yet, so the main window pointer
// cannot be retrieved using gtk_widget_get_root() or similar in the child
static double
default_sidebar_width()
{
    return std::max(156.0, std::round(212.0 * cirruskit::ui_scale_factor()));
}

static constexpr double kSidebarWidthMin = 112.0;
static constexpr double kSidebarWidthMax = 520.0;

static std::string
sidebar_width_config_path()
{
    const char* cfg = g_get_user_config_dir();
    std::string dir = (cfg && *cfg) ? (std::string(cfg) + "/orion-ui") : (std::string(g_get_home_dir()) + "/.config/orion-ui");
    return dir + "/sidebar-width";
}

static std::optional<int> s_cached_sidebar_width;

static double
load_saved_sidebar_width()
{
    if (s_cached_sidebar_width.has_value()) {
        const double cached = static_cast<double>(*s_cached_sidebar_width);
        if (cached >= kSidebarWidthMin && cached <= kSidebarWidthMax) {
            return cached;
        }
        return default_sidebar_width();
    }

    std::string path = sidebar_width_config_path();
    gchar* contents = nullptr;
    gsize len = 0;
    if (g_file_get_contents(path.c_str(), &contents, &len, nullptr) && contents) {
        double w = std::round(g_ascii_strtod(contents, nullptr));
        g_free(contents);
        if (w >= kSidebarWidthMin && w <= kSidebarWidthMax) {
            s_cached_sidebar_width = static_cast<int>(w);
            return w;
        }
    }
    s_cached_sidebar_width = 0;
    return default_sidebar_width();
}

static void
save_sidebar_width(double width)
{
    const double rounded = std::round(width);
    if (rounded >= kSidebarWidthMin && rounded <= kSidebarWidthMax) {
        s_cached_sidebar_width = static_cast<int>(rounded);
    }
    std::string path = sidebar_width_config_path();
    gchar* dir = g_path_get_dirname(path.c_str());
    if (dir) {
        g_mkdir_with_parents(dir, 0700);
        g_free(dir);
    }
    char buf[32];
    g_snprintf(buf, sizeof(buf), "%.0f\n", rounded);
    g_file_set_contents(path.c_str(), buf, -1, nullptr);
}

static void
main_window_apply_sidebar_width(MainWindow* self, double width)
{
    int win_w = gtk_widget_get_width(GTK_WIDGET(self));
    double max_allowed = kSidebarWidthMax;
    if (win_w > 0) {
        max_allowed = std::min(kSidebarWidthMax, std::max(default_sidebar_width(), win_w * 0.5));
    }
    double clamped = std::round(std::clamp(width, kSidebarWidthMin, max_allowed));
    self->sidebar_width = clamped;
    adw_overlay_split_view_set_min_sidebar_width(self->overlay_split_view, clamped);
    adw_overlay_split_view_set_max_sidebar_width(self->overlay_split_view, clamped);
}

static void
on_sidebar_resize_drag_begin(GtkGestureDrag* gesture, gdouble start_x, gdouble start_y, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    int cur_w = gtk_widget_get_width(GTK_WIDGET(self->sidebar));
    self->sidebar_drag_start_width = cur_w > 0 ? static_cast<double>(cur_w) : self->sidebar_width;
    self->sidebar_drag_start_local_x = start_x;

    graphene_point_t local_pt = GRAPHENE_POINT_INIT(static_cast<float>(start_x), static_cast<float>(start_y));
    graphene_point_t root_pt {};
    if (gtk_widget_compute_point(self->sidebar_resize_handle, GTK_WIDGET(self), &local_pt, &root_pt)) {
        self->sidebar_drag_start_root_x = static_cast<double>(root_pt.x);
    } else {
        self->sidebar_drag_start_root_x = self->sidebar_drag_start_width;
    }
    gtk_widget_add_css_class(self->sidebar_resize_handle, "orion-resizing");
}

static void
on_sidebar_resize_drag_update(GtkGestureDrag* gesture, gdouble offset_x, gdouble offset_y, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    graphene_point_t local_pt = GRAPHENE_POINT_INIT(
        static_cast<float>(self->sidebar_drag_start_local_x + offset_x),
        0.0f);
    graphene_point_t root_pt {};
    double delta = offset_x;
    if (gtk_widget_compute_point(self->sidebar_resize_handle, GTK_WIDGET(self), &local_pt, &root_pt)) {
        delta = static_cast<double>(root_pt.x) - self->sidebar_drag_start_root_x;
    }
    main_window_apply_sidebar_width(self, self->sidebar_drag_start_width + delta);
}

static void
on_sidebar_resize_drag_end(GtkGestureDrag* gesture, gdouble offset_x, gdouble offset_y, gpointer user_data)
{
    MainWindow* self = MAIN_WINDOW(user_data);
    gtk_widget_remove_css_class(self->sidebar_resize_handle, "orion-resizing");
    save_sidebar_width(self->sidebar_width);
}

static void
on_sidebar_resize_double_click(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    if (n_press == 2) {
        MainWindow* self = MAIN_WINDOW(user_data);
        main_window_apply_sidebar_width(self, default_sidebar_width());
        save_sidebar_width(self->sidebar_width);
    }
}

static void
main_window_setup_sidebar_resize(MainWindow* self)
{
    self->sidebar_width = load_saved_sidebar_width();
    main_window_apply_sidebar_width(self, self->sidebar_width);

    if (!self->sidebar_resize_handle) {
        return;
    }
    GdkCursor* cursor = gdk_cursor_new_from_name("col-resize", nullptr);
    if (!cursor) {
        cursor = gdk_cursor_new_from_name("ew-resize", nullptr);
    }
    if (cursor) {
        gtk_widget_set_cursor(self->sidebar_resize_handle, cursor);
        g_object_unref(cursor);
    }

    GtkGesture* drag = gtk_gesture_drag_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), GDK_BUTTON_PRIMARY);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_sidebar_resize_drag_begin), self);
    g_signal_connect(drag, "drag-update", G_CALLBACK(on_sidebar_resize_drag_update), self);
    g_signal_connect(drag, "drag-end", G_CALLBACK(on_sidebar_resize_drag_end), self);
    gtk_widget_add_controller(self->sidebar_resize_handle, GTK_EVENT_CONTROLLER(drag));

    GtkGesture* dbl = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(dbl), GDK_BUTTON_PRIMARY);
    g_signal_connect(dbl, "pressed", G_CALLBACK(on_sidebar_resize_double_click), self);
    gtk_widget_add_controller(self->sidebar_resize_handle, GTK_EVENT_CONTROLLER(dbl));
}

static void
main_window_constructed(GObject* object)
{
    // always chain up first
    G_OBJECT_CLASS(main_window_parent_class)->constructed(object);

    MainWindow* self = MAIN_WINDOW(object);

    orion::log_verbose("main_window_constructed: profile_id=%d private=%d",
        self->wrapper.profile_id, static_cast<int>(self->private_mode)
    );

    self->wrapper.profile_world = orion_app_activate_profile_world(
        self->wrapper.profile_id, self->private_mode).lock();

    global_core_api->ref_ui_window();
    global_core_api->register_ui_window(static_cast<orion::UiWindowId>(self));

    g_type_ensure(ORION_TYPE_LIQUID_GLASS_VIEW);
    g_type_ensure(ORION_TYPE_WALLPAPER_GLASS);
    g_type_ensure(APP_HEADER_BAR_TYPE);
    g_type_ensure(APP_BOOKMARKS_BAR_TYPE);
    g_type_ensure(APP_FIND_BAR_TYPE);
    g_type_ensure(READING_LIST_TOGGLE_GROUP_TYPE);
    g_type_ensure(APP_SIDEBAR_TYPE);
    g_type_ensure(SEARCH_RECOMMENDATIONS_TYPE);
    g_type_ensure(WINDOW_LIST_BOX_TYPE);
    g_type_ensure(ORION_ACCELERATOR_ENTRY_TYPE);
    g_type_ensure(ORION_EDITABLE_CELL_ENTRY_TYPE);
    g_type_ensure(ORION_WEBVIEW_TAB_VIEW_TYPE);
    g_type_ensure(ORION_ADDRESS_ENTRY_TYPE);
    g_type_ensure(APP_SCALED_CONTAINER_TYPE);
    g_type_ensure(APP_TAB_BAR_TYPE);
    g_type_ensure(APP_TAB_SWITCHER_TYPE);
    g_type_ensure(APP_COMMAND_BAR_TYPE);
    g_type_ensure(APP_TYPE_ERASE_ELEMENTS_BAR);
    g_type_ensure(APP_TYPE_JS_SIDEBAR);

	g_signal_connect(self, "notify::profile-id", G_CALLBACK(on_profile_id_notify), NULL);

	gtk_widget_init_template(GTK_WIDGET(self));

    // Keep viewport cleanly below the seamless page-matched titlebar on all WebKitGTK builds.
    orion_liquid_glass_view_set_extend_content_to_top_edge(self->main_toolbar_view, FALSE);

    g_signal_connect(
        self->main_toolbar_view,
        "bar-height-changed",
        G_CALLBACK(on_liquid_glass_bar_height_changed),
        self);

    g_signal_connect(
        self->tab_overview,
        "notify::open",
        G_CALLBACK(on_tab_overview_open_notify),
        self);

    self->wrapper.trackpad_gestures = std::make_unique<orion::gtk::TrackpadGestures>(
        orion::gtk::TrackpadGestureWidgets{
            .window = self,
            .liquid_glass_view = self->main_toolbar_view,
            .tab_overview = self->tab_overview,
            .tab_switcher = GTK_WIDGET(self->tab_switcher),
            .page_content_overlay = self->page_content_overlay,
            .page_tabview_box = GTK_WIDGET(self->page_tabview_box),
            .swipe_back_pill = self->swipe_back_pill,
            .swipe_forward_pill = self->swipe_forward_pill,
            .pull_refresh_pill = self->pull_refresh_pill,
            .zoom_hud_revealer = self->zoom_hud_revealer,
            .zoom_hud_label = self->zoom_hud_label,
        }
    );

    GType types[1] = {ADW_TYPE_TAB_PAGE};
    gtk_drop_target_set_gtypes(self->drop_target, types, 1);

    // GListModel* controllers = gtk_widget_observe_controllers(GTK_WIDGET(self->tab_bar_box));
    // defer([controllers]{g_object_unref(controllers);});
    // GtkDropTarget* drop_target = GTK_DROP_TARGET(g_list_model_get_item(controllers, 0));
    // defer([drop_target]{g_object_unref(drop_target);});
    // GType types[] = {ADW_TYPE_TAB_PAGE};
    // gtk_drop_target_set_gtypes(drop_target, types, 1);


    
    // We need to call this at least once on startup to update profile button icon
    on_profile_id_notify(self, NULL, NULL);

	setup_context_menus(self);
    
#if ENABLE_KAGI_SERVICE
    // WebView factory must already be setup
    main_window_setup_kagi_service(self);
#endif

	g_signal_connect(self, "show", G_CALLBACK(on_show), NULL);
    g_signal_connect(self, "notify::window-id", G_CALLBACK(on_window_id_notify), NULL);
    g_signal_connect(self, "notify::fullscreened", G_CALLBACK(main_window_on_borderless_changed), NULL);
    g_signal_connect(self, "notify::is-active", G_CALLBACK(on_active_changed), NULL);
    g_signal_connect(self, "notify::maximized", G_CALLBACK(on_maximized_changed), NULL);

    // Sidebar layout (see main_window_apply_sidebar_layout)
    AdwStyleManager* style_manager = adw_style_manager_get_default();
    g_signal_connect_object(style_manager, "notify::dark", G_CALLBACK(on_style_manager_changed), self, G_CONNECT_DEFAULT);
    g_signal_connect_object(style_manager, "notify::high-contrast", G_CALLBACK(on_style_manager_changed), self, G_CONNECT_DEFAULT);
    main_window_update_theme_classes(self);
    g_signal_connect(self, "notify::window-id", G_CALLBACK(on_window_id_changed_update_space), NULL);
    g_signal_connect(self->overlay_split_view, "notify::show-sidebar",
        G_CALLBACK(on_overlay_split_view_sidebar_state_changed), self);
    g_signal_connect(self->overlay_split_view, "notify::collapsed",
        G_CALLBACK(on_overlay_split_view_sidebar_state_changed), self);
    if (self->sidebar_glass && self->page_content_box) {
        orion_wallpaper_glass_set_content_source(self->sidebar_glass, GTK_WIDGET(self->page_content_box));
    }
    main_window_setup_sidebar_resize(self);

    GtkEventController* motion_controller = gtk_event_controller_motion_new();
    g_signal_connect(motion_controller, "motion", G_CALLBACK(motion_evaluator), self);

    gtk_widget_add_controller(GTK_WIDGET(self), motion_controller);

    g_signal_connect(
        header_bar_get_window_list_button(self->header_bar), "clicked", G_CALLBACK(on_window_list_button_clicked), self
    );
    g_signal_connect(
        header_bar_get_privacy_button(self->header_bar), "clicked", G_CALLBACK(on_privacy_button_clicked), self
    );
    g_signal_connect(
        header_bar_get_rss_feeds_button(self->header_bar), "clicked", G_CALLBACK(on_rss_feeds_button_clicked), self
    );
    g_signal_connect(
        header_bar_get_page_tweaks_button(self->header_bar), "clicked", G_CALLBACK(on_page_tweaks_button_clicked), self
    );
    g_signal_connect(
        header_bar_get_add_page_to_button(self->header_bar), "clicked", G_CALLBACK(on_add_page_to_button_clicked), self
    );
    g_signal_connect(
        header_bar_get_history_button(self->header_bar), "clicked", G_CALLBACK(on_history_button_clicked), self
    );
    g_signal_connect(
        header_bar_get_certificates_button(self->header_bar), "clicked", G_CALLBACK(on_certificates_button_clicked), self
    );

    GtkEventController* key_controller = gtk_event_controller_key_new();
    g_signal_connect(key_controller, "key-pressed", G_CALLBACK(key_pressed_cb), NULL);
    // Takes ownership of the controller object
    gtk_widget_add_controller(GTK_WIDGET(self), key_controller);
    
    header_bar_set_sidebar_button_toggled_callback(self->header_bar, main_window_on_sidebar_toggled, self);

    sidebar_set_sidebar_button_clicked_callback(self->sidebar, on_sidebar_button_clicked, self);

    orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_sidebar_button(self->header_bar)),
        on_sidebar_button_secondary_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_window_list_button(self->header_bar)),
        on_window_list_button_secondary_released
    );
	orion::gtk::register_left_and_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_profiles_button(self->header_bar)),
        on_profiles_button_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_address_focus_mode_button(self->header_bar)),
        on_address_focus_mode_button_secondary_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_reader_mode_button(self->header_bar)),
        on_reader_mode_button_secondary_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_rss_feeds_button(self->header_bar)),
        on_rss_feeds_button_secondary_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_certificates_button(self->header_bar)),
        on_certificates_button_secondary_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_reload_page_button(self->header_bar)),
        on_reload_page_button_secondary_released
    );
	orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_new_tab_button(self->header_bar)),
        on_new_tab_button_secondary_released
    );
    // We want the same behavior as right-click
    orion::gtk::register_left_long_click(
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_new_tab_button(self->header_bar)),
        on_new_tab_button_secondary_released
    );
	orion::gtk::register_left_click( // only left-click is needed here
        GTK_WIDGET(self), GTK_WIDGET(header_bar_get_share_button(self->header_bar)),
        on_share_button_released
    );
    orion::gtk::register_right_click(
        GTK_WIDGET(self), GTK_WIDGET(self->header_bar),
        on_toolbar_box_secondary_released
    );

    orion::gtk::WeakRefWrapper self_weak(self);
    self->wrapper.profiles_change_observer = global_core_api->profiles_change().add_observer(
        [self_weak](const orion::ProfilesChange& change){
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            main_window_on_profiles_change(self, change);
        }
    );

    self->wrapper.windows_change_observer = global_core_api->windows_change().add_observer(
        [self_weak](const orion::WindowsChange& change){
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            on_windows_change(self, change);
        }
    );

    self->wrapper.bookmarks_change_observer = global_core_api->bookmarks_change().add_observer(
        [self_weak](const orion::BookmarksChange& change){
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            on_bookmarks_change(self, change);
        }
    );

#if ENABLE_ITP_SUMMARY
    WebExtensions::WebExtensionWebViewFactory& factory = main_window_get_current_webview_factory(self);
    WebKitNetworkSession* network_session = WEBKIT_NETWORK_SESSION(factory.network_session());
    webkit_network_session_get_itp_summary(network_session, NULL, get_itp_summary_ready_cb, NULL);
#endif // ENABLE_ITP_SUMMARY

    // Restore the last maximized state
    global_core_api->get_setting(self->wrapper.profile_id, orion::settings::appearance::start_maximized,
        [self_weak](orion::GetSettingReply<bool> reply){
            VERIFY_LOG(reply.err);
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            MainWindow* self = MAIN_WINDOW(self_strong.get());

            if (reply.value) {
                gtk_window_maximize(GTK_WINDOW(self));
            }
        }
    );

    global_core_api->get_programmable_buttons({.profile_id = self->wrapper.profile_id}, [self_weak](orion::GetProgrammableButtonsReply reply){
        VERIFY_LOG(reply.err);
        auto self_strong = self_weak.lock();
        if(!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());
        for(auto& button: reply.items)
        {
            GtkShortcut* shortcut = orion::gtk::programmable_button_parse_shortcut(button);
            self->wrapper.programmable_button_shortcut_map->insert_or_assign(button.id.value(), shortcut);
            //this takes ownership of shortcut, meaning we transfer the ref local to this scope
            gtk_shortcut_controller_add_shortcut(self->programmable_button_shortcut_controller, shortcut);
        }
    });

    self->wrapper.programmable_buttons_observer = global_core_api->programmable_buttons_change().add_observer(
    [self_weak](const orion::ProgrammableButtonsChange& change){
        auto self_strong = self_weak.lock();
        if(!self_strong) return;
        MainWindow* self = MAIN_WINDOW(self_strong.get());

        for(auto& created : change.created)
        {
            GtkShortcut* shortcut = orion::gtk::programmable_button_parse_shortcut(created);
            self->wrapper.programmable_button_shortcut_map->insert_or_assign(created.id.value(), shortcut);
            //this takes ownership of shortcut, meaning we transfer the ref local to this scope
            gtk_shortcut_controller_add_shortcut(self->programmable_button_shortcut_controller, shortcut);
        }
        for(auto& updated : change.updated)
        {
            if(self->wrapper.programmable_button_shortcut_map->contains(updated.id.value()))
            {
                auto shortcut_strong = self->wrapper.programmable_button_shortcut_map->at(updated.id.value());
                GtkShortcut* shortcut = GTK_SHORTCUT(shortcut_strong.get());

                GtkShortcutAction* action = orion::gtk::programmable_button_parse_action(updated);
                gtk_shortcut_set_action(shortcut, action);
                
                GtkShortcutTrigger* trigger = orion::gtk::programmable_button_parse_trigger(updated);
                gtk_shortcut_set_trigger(shortcut, trigger);

                GVariant* args = orion::gtk::programmable_button_parse_args(updated);
                gtk_shortcut_set_arguments(shortcut, args);
            }
            else
            {
                GtkShortcut* shortcut = orion::gtk::programmable_button_parse_shortcut(updated);
                self->wrapper.programmable_button_shortcut_map->insert_or_assign(updated.id.value(), shortcut);
                gtk_shortcut_controller_add_shortcut(self->programmable_button_shortcut_controller, shortcut);
            }
        }
        for(auto& deleted : change.deleted)
        {
            auto shortcut_map_node = self->wrapper.programmable_button_shortcut_map->extract(deleted);
            if(shortcut_map_node)
            {
                GtkShortcut* shortcut = GTK_SHORTCUT(shortcut_map_node.mapped().get());

                gtk_shortcut_controller_remove_shortcut(self->programmable_button_shortcut_controller, shortcut);
            }
        }
    });
}

// profile_id and window_id of main window are not set here yet
static void
main_window_init(MainWindow* win)
{
    std::construct_at(&win->wrapper);
    win->initial_address_focus_pending = TRUE;
    win->initial_tabs_loaded = FALSE;
    win->initial_toolbar_ready = FALSE;
    win->pending_focus_webview_on_activate = FALSE;
    win->initial_address_focus_timer_id = 0;
    win->wrapper.tab_view_map = new std::map<orion::WindowId, OrionWebviewTabView*>();
    win->wrapper.programmable_button_shortcut_map = new std::map<orion::ProgrammableButtonId, orion::gtk::StrongRefWrapper>();

    orion::gtk::main_window::register_actions(win);


    GActionMap* action_map = G_ACTION_MAP(win);

    //when touching any even seemingly unrelated expression usages in this function, please make sure to check whether ref counting is not messed up 
    GtkExpression* tab_view_exp = gtk_property_expression_new_for_pspec(NULL, obj_properties[PROP_TAB_VIEW]);
    defer([tab_view_exp]{ gtk_expression_unref(tab_view_exp); });
    GtkExpression* can_go_back_exp = gtk_property_expression_new(ORION_WEBVIEW_TAB_VIEW_TYPE, gtk_expression_ref(tab_view_exp), "can-go-back");
    GtkExpression* can_go_forward_exp = gtk_property_expression_new(ORION_WEBVIEW_TAB_VIEW_TYPE, gtk_expression_ref(tab_view_exp), "can-go-forward");
    GtkExpression* reader_mode_enabled_exp = gtk_property_expression_new(ORION_WEBVIEW_TAB_VIEW_TYPE, gtk_expression_ref(tab_view_exp), "reader-mode-enabled");

    GAction* action = g_action_map_lookup_action(action_map, "back");
    gtk_expression_bind(can_go_back_exp, action, "enabled", win);
    
    action = g_action_map_lookup_action(action_map, "forward");
    gtk_expression_bind(can_go_forward_exp, action, "enabled", win);

    action = g_action_map_lookup_action(action_map, "exit-reader-mode");
    gtk_expression_bind(gtk_expression_ref(reader_mode_enabled_exp), action, "enabled", win);

    auto state_handler = [](gpointer data){
        MainWindow* win = MAIN_WINDOW(data);

        GValue val = G_VALUE_INIT;
        g_value_init(&val, G_TYPE_BOOLEAN);
        if(!gtk_expression_watch_evaluate(win->reader_mode_enabled_watch, &val))
        {
            return;
        }

        orion::gtk::set_boolean_action_state(G_ACTION_MAP(data), "toggle-reader", g_value_get_boolean(&val));
        g_value_unset(&val);
    };

    win->reader_mode_enabled_watch = gtk_expression_watch(reader_mode_enabled_exp, win, state_handler, win, NULL);
    gtk_expression_unref(reader_mode_enabled_exp);
    // do all the setup of children widgets in constructed() to be able to use profile_id and window_id easily
}

static GtkWidget*
find_dialog_sheet_container(GtkWidget* root, int depth)
{
    if (!root || depth > 6) {
        return nullptr;
    }
    const char* css = gtk_widget_get_css_name(root);
    if (css && (g_strcmp0(css, "floating-sheet") == 0 || g_strcmp0(css, "bottom-sheet") == 0)) {
        return root;
    }
    for (GtkWidget* child = gtk_widget_get_first_child(root);
         child != nullptr;
         child = gtk_widget_get_next_sibling(child)) {
        if (GtkWidget* found = find_dialog_sheet_container(child, depth + 1)) {
            return found;
        }
    }
    return nullptr;
}

static void
snapshot_child_in_window_space(
    GtkWidget* window,
    GtkWidget* parent,
    GtkWidget* child,
    GtkSnapshot* snapshot)
{
    if (!window || !parent || !child || !snapshot) {
        return;
    }
    const graphene_point_t origin = GRAPHENE_POINT_INIT(0.0f, 0.0f);
    graphene_point_t pt{};
    if (!gtk_widget_compute_point(parent, window, &origin, &pt)) {
        return;
    }
    gtk_snapshot_save(snapshot);
    if (std::fabs(pt.x) > 0.001f || std::fabs(pt.y) > 0.001f) {
        gtk_snapshot_translate(snapshot, &pt);
    }
    gtk_widget_snapshot_child(parent, child, snapshot);
    gtk_snapshot_restore(snapshot);
}

static void
clear_card_blur_cache(MainWindow* self)
{
    g_clear_object(&self->card_blur_cache);
    self->card_blur_fingerprint = 0;
    self->card_blur_w = 0.0f;
    self->card_blur_h = 0.0f;
    self->card_blur_dark = FALSE;
}

static inline void
card_fnv1a_mix_u64(uint64_t& h, uint64_t v)
{
    h ^= v;
    h *= 1099511628211ULL;
}

static inline void
card_fnv1a_mix_i32(uint64_t& h, int32_t v)
{
    card_fnv1a_mix_u64(h, static_cast<uint64_t>(static_cast<uint32_t>(v)));
}

static inline int32_t
card_quantize_half_px(float v)
{
    return static_cast<int32_t>(std::lround(v * 2.0f));
}

static bool
card_rects_intersect(const graphene_rect_t& a, const graphene_rect_t& b)
{
    return (a.origin.x < b.origin.x + b.size.width) &&
           (b.origin.x < a.origin.x + a.size.width) &&
           (a.origin.y < b.origin.y + b.size.height) &&
           (b.origin.y < a.origin.y + a.size.height);
}

static void
hash_render_node_region(
    GskRenderNode* node,
    const graphene_rect_t* region,
    uint64_t& h,
    int depth,
    int& visited)
{
    if (!node || depth > 24 || visited >= 96) {
        return;
    }

    graphene_rect_t bounds{};
    gsk_render_node_get_bounds(node, &bounds);
    if (region != nullptr && !card_rects_intersect(bounds, *region)) {
        return;
    }

    ++visited;
    const GskRenderNodeType type = gsk_render_node_get_node_type(node);
    card_fnv1a_mix_u64(h, static_cast<uint64_t>(type));
    card_fnv1a_mix_i32(h, card_quantize_half_px(bounds.origin.x));
    card_fnv1a_mix_i32(h, card_quantize_half_px(bounds.origin.y));
    card_fnv1a_mix_i32(h, card_quantize_half_px(bounds.size.width));
    card_fnv1a_mix_i32(h, card_quantize_half_px(bounds.size.height));

    switch (type) {
        case GSK_CONTAINER_NODE: {
            const guint n = gsk_container_node_get_n_children(node);
            card_fnv1a_mix_u64(h, static_cast<uint64_t>(n));
            for (guint i = 0; i < n && visited < 96; ++i) {
                hash_render_node_region(
                    gsk_container_node_get_child(node, i), region, h, depth + 1, visited);
            }
            break;
        }
        case GSK_TRANSFORM_NODE: {
            GskTransform* xf = gsk_transform_node_get_transform(node);
            const graphene_rect_t* child_region = region;
            graphene_rect_t translated_region{};
            if (xf) {
                const GskTransformCategory cat = gsk_transform_get_category(xf);
                if (cat == GSK_TRANSFORM_CATEGORY_2D_TRANSLATE) {
                    float dx = 0.0f;
                    float dy = 0.0f;
                    gsk_transform_to_translate(xf, &dx, &dy);
                    card_fnv1a_mix_i32(h, card_quantize_half_px(dx));
                    card_fnv1a_mix_i32(h, card_quantize_half_px(dy));
                    if (region != nullptr) {
                        translated_region = GRAPHENE_RECT_INIT(
                            region->origin.x - dx,
                            region->origin.y - dy,
                            region->size.width,
                            region->size.height);
                        child_region = &translated_region;
                    }
                } else if (cat != GSK_TRANSFORM_CATEGORY_IDENTITY) {
                    graphene_matrix_t m;
                    gsk_transform_to_matrix(xf, &m);
                    float vals[16];
                    graphene_matrix_to_float(&m, vals);
                    for (int i = 0; i < 16; ++i) {
                        card_fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(vals[i] * 1000.0f)));
                    }
                    child_region = nullptr;
                }
            }
            hash_render_node_region(
                gsk_transform_node_get_child(node), child_region, h, depth + 1, visited);
            break;
        }
        case GSK_CLIP_NODE:
            hash_render_node_region(gsk_clip_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_ROUNDED_CLIP_NODE:
            hash_render_node_region(gsk_rounded_clip_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_OPACITY_NODE:
            card_fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(gsk_opacity_node_get_opacity(node) * 1000.0f)));
            hash_render_node_region(gsk_opacity_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_COLOR_MATRIX_NODE:
            hash_render_node_region(gsk_color_matrix_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_BLUR_NODE:
            card_fnv1a_mix_i32(h, card_quantize_half_px(gsk_blur_node_get_radius(node)));
            hash_render_node_region(gsk_blur_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_SHADOW_NODE:
            hash_render_node_region(gsk_shadow_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_TEXTURE_NODE: {
            GdkTexture* tex = gsk_texture_node_get_texture(node);
            card_fnv1a_mix_u64(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tex)));
            if (tex) {
                card_fnv1a_mix_i32(h, gdk_texture_get_width(tex));
                card_fnv1a_mix_i32(h, gdk_texture_get_height(tex));
            }
            break;
        }
        case GSK_TEXTURE_SCALE_NODE: {
            GdkTexture* tex = gsk_texture_scale_node_get_texture(node);
            card_fnv1a_mix_u64(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tex)));
            if (tex) {
                card_fnv1a_mix_i32(h, gdk_texture_get_width(tex));
                card_fnv1a_mix_i32(h, gdk_texture_get_height(tex));
            }
            break;
        }
        case GSK_COLOR_NODE: {
            const GdkRGBA* c = gsk_color_node_get_color(node);
            if (c) {
                card_fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->red * 255.0f)));
                card_fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->green * 255.0f)));
                card_fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->blue * 255.0f)));
                card_fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->alpha * 255.0f)));
            }
            break;
        }
        default:
            card_fnv1a_mix_u64(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(node)));
            break;
    }
}

static uint64_t
compute_card_backdrop_fingerprint(GskRenderNode* node, const graphene_rect_t* region)
{
    if (!node) {
        return 0;
    }
    uint64_t h = 14695981039346656037ULL;
    int visited = 0;
    hash_render_node_region(node, region, h, 0, visited);
    if (visited == 0) {
        return 0;
    }
    return h == 0 ? 1ULL : h;
}

static GdkTexture*
acquire_card_blur_backdrop(
    MainWindow* self,
    GtkWidget* widget,
    GskRenderNode* bg_node,
    float w,
    float h,
    gboolean dark)
{
    if (cirrus::power::should_save_power()) {
        clear_card_blur_cache(self);
        return nullptr;
    }
    if (!bg_node || w <= 1.0f || h <= 1.0f) {
        return nullptr;
    }

    const uint64_t fingerprint = compute_card_backdrop_fingerprint(bg_node, nullptr);
    const bool cache_hit =
        self->card_blur_cache != nullptr &&
        fingerprint != 0ULL &&
        fingerprint == self->card_blur_fingerprint &&
        std::fabs(self->card_blur_w - w) < 0.5f &&
        std::fabs(self->card_blur_h - h) < 0.5f &&
        self->card_blur_dark == dark;
    if (cache_hit) {
        return self->card_blur_cache;
    }

    GtkNative* native = gtk_widget_get_native(widget);
    GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
    if (!renderer) {
        return nullptr;
    }

    GdkTexture* tex = orion_liquid_glass_render_card_backdrop(renderer, bg_node, w, h, dark);
    if (!tex) {
        return nullptr;
    }

    g_clear_object(&self->card_blur_cache);
    self->card_blur_cache = tex;
    self->card_blur_fingerprint = fingerprint;
    self->card_blur_w = w;
    self->card_blur_h = h;
    self->card_blur_dark = dark;
    return self->card_blur_cache;
}

static void
main_window_unmap(GtkWidget* widget)
{
    clear_card_blur_cache(MAIN_WINDOW(widget));
    GTK_WIDGET_CLASS(main_window_parent_class)->unmap(widget);
}

static void
main_window_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    MainWindow* self = MAIN_WINDOW(widget);
    if (gtk_widget_has_css_class(widget, "orion-hc")) {
        clear_card_blur_cache(self);
        GTK_WIDGET_CLASS(main_window_parent_class)->snapshot(widget, snapshot);
        return;
    }

    GtkWidget* dialog_host = gtk_widget_get_first_child(widget);
    const bool is_dialog_host = dialog_host &&
        g_strcmp0(gtk_widget_get_css_name(dialog_host), "dialog-host") == 0;
    GtkWidget* base_content = is_dialog_host ? gtk_widget_get_first_child(dialog_host) : nullptr;

    bool has_visible_dialog = false;
    if (base_content) {
        for (GtkWidget* sib = gtk_widget_get_next_sibling(base_content);
             sib != nullptr;
             sib = gtk_widget_get_next_sibling(sib)) {
            if (gtk_widget_get_visible(sib) && gtk_widget_get_mapped(sib)) {
                has_visible_dialog = true;
                break;
            }
        }
    }

    const bool has_cmd_bar =
        self->command_bar != nullptr &&
        command_bar_is_rendered(self->command_bar) &&
        gtk_widget_get_visible(GTK_WIDGET(self->command_bar)) &&
        gtk_widget_get_mapped(GTK_WIDGET(self->command_bar)) &&
        self->tab_overview != nullptr &&
        !adw_tab_overview_get_open(self->tab_overview);

    if (!is_dialog_host || !base_content || (!has_visible_dialog && !has_cmd_bar)) {
        clear_card_blur_cache(self);
        GTK_WIDGET_CLASS(main_window_parent_class)->snapshot(widget, snapshot);
        return;
    }

    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) {
        GTK_WIDGET_CLASS(main_window_parent_class)->snapshot(widget, snapshot);
        return;
    }

    AdwStyleManager* mgr = adw_style_manager_get_default();
    const gboolean dark =
        ((mgr && adw_style_manager_get_dark(mgr)) || gtk_widget_has_css_class(widget, "orion-dark"))
            ? TRUE
            : FALSE;

    // Prime the GTK4 render-node cache for the full widget hierarchy first.
    // GTK4's gtk_widget_queue_draw() walks up the parent chain and returns early
    // if any ancestor has a NULL render_node. Because we composite subtrees
    // (AdwDialog sheet / CommandBar card) over Liquid Glass directly, skipping
    // dialog_host / dialog / floating-sheet / scrim would leave their render_nodes
    // NULL and silently drop subsequent repaints inside dialogs & CommandBar.
    // All snapshot_child_in_window_space() calls below reuse these cached nodes in O(1).
    {
        GtkSnapshot* prime_snap = gtk_snapshot_new();
        GTK_WIDGET_CLASS(main_window_parent_class)->snapshot(widget, prime_snap);
        if (GskRenderNode* prime_node = gtk_snapshot_free_to_node(prime_snap)) {
            gsk_render_node_unref(prime_node);
        }
    }

    const bool power_save = cirrus::power::should_save_power();
    if (power_save) {
        clear_card_blur_cache(self);
    }

    // 1. Render base browser scene (and CommandBar with live GPU Liquid Glass if open).
    //    In power-saving mode, matte glass cards do not sample the backdrop node, so skip
    //    creating throwaway offscreen scene_snap / under_snap render nodes and backdrop hashing.
    GskRenderNode* bg_node = nullptr;
    GtkSnapshot* scene_snap = (has_visible_dialog && !power_save) ? gtk_snapshot_new() : nullptr;
    GtkSnapshot* base_target = scene_snap ? scene_snap : snapshot;

    if (has_cmd_bar) {
        GtkWidget* cmd_widget = GTK_WIDGET(self->command_bar);
        GtkWidget* cmd_overlay = gtk_widget_get_parent(cmd_widget);
        GtkWidget* scrim = gtk_widget_get_first_child(cmd_widget);
        GtkWidget* card_clamp = scrim ? gtk_widget_get_first_child(scrim) : nullptr;
        GtkWidget* card = card_clamp ? gtk_widget_get_first_child(card_clamp) : nullptr;

        graphene_rect_t card_rect{};
        if (cmd_overlay && scrim && card_clamp && card) {
            GskRenderNode* under_node = nullptr;
            if (!power_save) {
                GtkSnapshot* under_snap = gtk_snapshot_new();
                for (GtkWidget* child = gtk_widget_get_first_child(cmd_overlay);
                     child != nullptr;
                     child = gtk_widget_get_next_sibling(child)) {
                    if (child == cmd_widget || !gtk_widget_get_visible(child)) {
                        continue;
                    }
                    snapshot_child_in_window_space(widget, cmd_overlay, child, under_snap);
                }
                under_node = gtk_snapshot_free_to_node(under_snap);
                if (under_node) {
                    gtk_snapshot_append_node(base_target, under_node);
                }
            } else {
                for (GtkWidget* child = gtk_widget_get_first_child(cmd_overlay);
                     child != nullptr;
                     child = gtk_widget_get_next_sibling(child)) {
                    if (child == cmd_widget || !gtk_widget_get_visible(child)) {
                        continue;
                    }
                    snapshot_child_in_window_space(widget, cmd_overlay, child, base_target);
                }
            }

            const float anim_t = std::clamp(command_bar_get_anim_progress(self->command_bar), 0.0f, 1.05f);
            const bool bounds_ready =
                gtk_widget_compute_bounds(card, widget, &card_rect) &&
                card_rect.size.width > 2.0f && card_rect.size.height > 2.0f;

            if (bounds_ready && anim_t > 0.002f) {
                const float base_opacity = static_cast<float>(
                    gtk_widget_get_opacity(cmd_widget) * gtk_widget_get_opacity(scrim));
                const float scrim_alpha = std::clamp(anim_t, 0.0f, 1.0f) * base_opacity;
                const float card_alpha = std::clamp(anim_t * 1.40f, 0.0f, 1.0f) * base_opacity;
                const float scale = 0.955f + 0.045f * anim_t;
                const float dy = -10.0f * (1.0f - anim_t);

                const graphene_rect_t full_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
                const GdkRGBA scrim_col = dark
                    ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.24f * scrim_alpha}
                    : GdkRGBA{0.0f, 0.0f, 0.0f, 0.14f * scrim_alpha};
                gtk_snapshot_append_color(base_target, &scrim_col, &full_rect);

                // Top-center pivot so the search input glides cleanly downward without
                // shifting vertically when results are present.
                const float px = card_rect.origin.x + card_rect.size.width * 0.5f;
                const float py = card_rect.origin.y + std::min(card_rect.size.height * 0.22f, 44.0f);
                const bool xform_active = (std::fabs(scale - 1.0f) > 0.0005f || std::fabs(dy) > 0.05f);

                const graphene_rect_t anim_rect = xform_active
                    ? GRAPHENE_RECT_INIT(
                          px + (card_rect.origin.x - px) * scale,
                          py + dy + (card_rect.origin.y - py) * scale,
                          card_rect.size.width * scale,
                          card_rect.size.height * scale)
                    : card_rect;

                const bool push_op = (card_alpha < 0.995f);
                if (push_op) {
                    gtk_snapshot_push_opacity(base_target, card_alpha);
                }

                // Single unified opacity group for both the GPU frosted backdrop and the card UI:
                // zero double-blending on Frame 0 and one fewer offscreen FBO per frame.
                GdkTexture* cmd_blur_tex = (!power_save && !has_visible_dialog)
                    ? acquire_card_blur_backdrop(self, widget, under_node, w, h, dark)
                    : nullptr;
                orion_liquid_glass_append_card_with_backdrop(
                    base_target, under_node, cmd_blur_tex, w, h, &anim_rect, 16.0f * scale, 1.0f, dark);

                if (xform_active) {
                    const graphene_point_t pivot = GRAPHENE_POINT_INIT(px, py + dy);
                    const graphene_point_t inv_pivot = GRAPHENE_POINT_INIT(-px, -py);
                    gtk_snapshot_save(base_target);
                    gtk_snapshot_translate(base_target, &pivot);
                    gtk_snapshot_scale(base_target, scale, scale);
                    gtk_snapshot_translate(base_target, &inv_pivot);
                }
                snapshot_child_in_window_space(widget, scrim, card_clamp, base_target);
                if (xform_active) {
                    gtk_snapshot_restore(base_target);
                }
                if (push_op) {
                    gtk_snapshot_pop(base_target);
                }
            }

            if (under_node) {
                gsk_render_node_unref(under_node);
            }
        } else {
            snapshot_child_in_window_space(widget, dialog_host, base_content, base_target);
        }
    } else {
        snapshot_child_in_window_space(widget, dialog_host, base_content, base_target);
    }

    if (scene_snap) {
        bg_node = gtk_snapshot_free_to_node(scene_snap);
        if (bg_node) {
            gtk_snapshot_append_node(snapshot, bg_node);
        }
    }

    // 2. Render each presented AdwDialog (Touch ID / Passkeys / Keychain / Alerts / Settings)
    //    over a live GPU Liquid Glass card sampling bg_node (reusing cached 0.25x blur).
    if (has_visible_dialog) {
        GdkTexture* dialog_blur_tex = !power_save
            ? acquire_card_blur_backdrop(self, widget, bg_node, w, h, dark)
            : nullptr;
        for (GtkWidget* dlg = gtk_widget_get_next_sibling(base_content);
             dlg != nullptr;
             dlg = gtk_widget_get_next_sibling(dlg)) {
            if (!gtk_widget_get_visible(dlg) || !gtk_widget_get_mapped(dlg)) {
                continue;
            }

            GtkWidget* sheet_container = find_dialog_sheet_container(dlg, 0);
            GtkWidget* dimming = nullptr;
            GtkWidget* sheet = nullptr;
            if (sheet_container) {
                for (GtkWidget* child = gtk_widget_get_first_child(sheet_container);
                     child != nullptr;
                     child = gtk_widget_get_next_sibling(child)) {
                    const char* css = gtk_widget_get_css_name(child);
                    if (css && g_strcmp0(css, "dimming") == 0) {
                        dimming = child;
                    } else if (css && g_strcmp0(css, "sheet") == 0) {
                        sheet = child;
                    }
                }
            }

            graphene_rect_t card_rect{};
            if (sheet_container && sheet && gtk_widget_get_visible(sheet) &&
                gtk_widget_compute_bounds(sheet, widget, &card_rect) &&
                card_rect.size.width > 2.0f && card_rect.size.height > 2.0f) {
                const float ancestor_opacity = static_cast<float>(
                    gtk_widget_get_opacity(dlg) * gtk_widget_get_opacity(sheet_container));
                const float card_opacity = ancestor_opacity * static_cast<float>(gtk_widget_get_opacity(sheet));

                if (dimming && gtk_widget_get_visible(dimming)) {
                    if (ancestor_opacity < 0.999f) {
                        gtk_snapshot_push_opacity(snapshot, ancestor_opacity);
                    }
                    snapshot_child_in_window_space(widget, sheet_container, dimming, snapshot);
                    if (ancestor_opacity < 0.999f) {
                        gtk_snapshot_pop(snapshot);
                    }
                }

                orion_liquid_glass_append_card_with_backdrop(
                    snapshot, bg_node, dialog_blur_tex, w, h, &card_rect, 18.0f, card_opacity, dark);

                if (ancestor_opacity < 0.999f) {
                    gtk_snapshot_push_opacity(snapshot, ancestor_opacity);
                }
                snapshot_child_in_window_space(widget, sheet_container, sheet, snapshot);
                if (ancestor_opacity < 0.999f) {
                    gtk_snapshot_pop(snapshot);
                }
            } else {
                snapshot_child_in_window_space(widget, dialog_host, dlg, snapshot);
            }
        }
    }

    if (bg_node) {
        gsk_render_node_unref(bg_node);
    }

    // Snapshot any extra direct window overlays after dialog_host
    for (GtkWidget* extra = gtk_widget_get_next_sibling(dialog_host);
         extra != nullptr;
         extra = gtk_widget_get_next_sibling(extra)) {
        if (gtk_widget_get_visible(extra)) {
            gtk_widget_snapshot_child(widget, extra, snapshot);
        }
    }
}

static void
main_window_class_init(MainWindowClass* klass)
{
    GTK_WINDOW_CLASS(klass)->close_request = main_window_close_request;
    GObjectClass* object_class = G_OBJECT_CLASS(klass);

    object_class->dispose = main_window_dispose;
    object_class->finalize = main_window_finalize;
    object_class->constructed = main_window_constructed;

    
    object_class->set_property = main_window_set_property;
    object_class->get_property = main_window_get_property;

    obj_properties[PROP_TAB_VIEW] = g_param_spec_object(
        "tab-view",
        NULL,
        NULL,
        orion_webview_tab_view_get_type(),
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS)
    );
    obj_properties[PROP_NEW_FROM_BACKEND_CB] = g_param_spec_pointer( //expects to take ownership of a raw pointer
        "done-cb",
        NULL,
        NULL,
        GParamFlags(G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS)
    );
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    obj_properties[PROP_READER_TEMPLATE_SCRIPT] = g_param_spec_boxed(
        "reader-template-script",
        NULL,
        NULL,
        WEBKIT_TYPE_USER_SCRIPT,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS)
    );
#endif

    gpointer iface = g_type_interface_peek(object_class, ORION_TYPE_WINDOW);

    obj_properties[PROP_WINDOW_ID] = g_param_spec_override(
        "window-id", g_object_interface_find_property(iface, "window-id"));
    obj_properties[PROP_PROFILE_ID] = g_param_spec_override(
        "profile-id", g_object_interface_find_property(iface, "profile-id"));
    obj_properties[PROP_PROFILE_DATA_HOLDER] = g_param_spec_override(
        "profile-data-holder", g_object_interface_find_property(iface, "profile-data-holder"));
    obj_properties[PROP_PRIVATE_MODE] = g_param_spec_override(
        "private-mode", g_object_interface_find_property(iface, "private-mode"));
    obj_properties[PROP_WEB_VIEW_FACTORY] = g_param_spec_override(
        "web-view-factory", g_object_interface_find_property(iface, "web-view-factory"));
    obj_properties[PROP_URI] = g_param_spec_override(
        "uri", g_object_interface_find_property(iface, "uri"));
    obj_properties[PROP_TLS_STATUS] = g_param_spec_override(
        "tls-status", g_object_interface_find_property(iface, "tls-status"));
    obj_properties[PROP_BACK_LIST] = g_param_spec_override(
        "back-list", g_object_interface_find_property(iface, "back-list"));
    obj_properties[PROP_FORWARD_LIST] = g_param_spec_override(
        "forward-list", g_object_interface_find_property(iface, "forward-list"));

    g_object_class_install_properties(object_class, N_PROPS, obj_properties);


    signals[SIG_PRIMARY_PRESSED] = g_signal_new(
        "primary-pressed", MAIN_WINDOW_TYPE, GSignalFlags(0), 0, NULL, NULL,
        g_cclosure_marshal_generic, G_TYPE_NONE, 2, G_TYPE_DOUBLE, G_TYPE_DOUBLE
    );

    
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->unmap = main_window_unmap;
    widget_class->snapshot = main_window_snapshot;

	gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/main_window/main_window.ui");

	GtkCssProvider* provider = gtk_css_provider_new();

	// Load system-wide CSS file (applies to all windows, dialogs, popovers, etc.)
	gtk_css_provider_load_from_resource(provider, GRESOURCE_PREFIX "/data/themes.css");
	GdkDisplay* display = gdk_display_get_default();
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_object_unref(provider);
    cirruskit::install_ui_scale_css_provider();
    cirruskit::install_menu_hover_controller();

    gtk_widget_class_bind_template_child(widget_class, MainWindow, header_bar);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, bookmarks_bar);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, find_bar);
	gtk_widget_class_bind_template_child(widget_class, MainWindow, page_content_box);
	gtk_widget_class_bind_template_child(widget_class, MainWindow, tab_overview);
	// TODO: bind right-click context menu dynamically to Previous and Next page toolbar buttons
    gtk_widget_class_bind_template_child(widget_class, MainWindow, overlay_split_view);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, sidebar_glass);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, sidebar);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, sidebar_resize_handle);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, main_ui_revealer);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, link_overlay_revealer);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, page_content_overlay);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, swipe_back_pill);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, swipe_forward_pill);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, pull_refresh_pill);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, zoom_hud_revealer);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, zoom_hud_label);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, link_label);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, page_tabview_box);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, main_box);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, tab_bar);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, drop_target);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, tab_switcher);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, command_bar);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, top_bar_overlay);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, programmable_button_shortcut_controller);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, erase_elements_bar);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, main_toolbar_view);
    gtk_widget_class_bind_template_child(widget_class, MainWindow, js_sidebar_split_view);

    gtk_widget_class_bind_template_callback(widget_class, on_create_tab);
    gtk_widget_class_bind_template_callback(widget_class, main_window_realize);
    gtk_widget_class_bind_template_callback(widget_class, main_window_unrealize);
    gtk_widget_class_bind_template_callback(widget_class, get_window_id_label);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_drop_controller_motion_enter);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_drop_controller_motion_leave);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_drop_target_accept);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_drop_target_drop);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_key_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_key_released);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_notify_is_active);
    gtk_widget_class_bind_template_callback(widget_class, on_main_window_primary_pressed);
    gtk_widget_class_bind_template_callback(widget_class, tab_switcher_overlay_get_child_position);
    gtk_widget_class_bind_template_callback(widget_class, page_content_overlay_get_child_position);
    gtk_widget_class_bind_template_callback(widget_class, on_mouse_motion);
}
