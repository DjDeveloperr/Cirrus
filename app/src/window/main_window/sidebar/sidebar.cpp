#define ENABLE_VERBOSE_LOGS 0

#include "sidebar.h"

#include <vector>
#include <map>
#include <string>
#include <memory>
#include <algorithm>
#include <cmath>
#include <libintl.h>

#include <common/src/log.h>
#include <core/settings.h>
#include <common/src/defer.h>
#include <common/src/uri.h>
#include <common/src/string_util.h>

#include "sidebar_bookmarks_columnview.h"
#include "sidebar_current_window_tabs_view.h"
#include "sidebar_reading_list_list_view.h"
#include "sidebar_windows_list_view.h"
#include "window/window_list_popover.h"
#include "config/default_config.h"
#include "util/click_util.h"
#include "util/design_util.h"
#include "util/dialog_util.h"
#include "util/text_util.h"
#include "util/ref_util.h"
#include "util/menu_util.h"
#include "util/action_util.h"
#include "util/tab_context_menu.h"
#include "util/window_observer_util.h"
#include "window/main_window/main_window.h"
#include "window/main_window/tab_anim_box.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/orion_webview_tabview_widgets/orion_address_entry.h"
#include "data_item/window_item.h"
#include "window/columnview/orion_window_selection_model.h"
#include "reading_list_toggle_group.h"
#include "sidebar_layout_sections.h"
#include "cirruskit/cirrus_spring.h"

namespace { // always wrap CppWrapper struct into anonymous namespace to avoid nasty ODR violations

enum class WorkspaceSwipeLock {
    None,
    Horizontal,
    Vertical,
};

struct CppWrapper {
    orion::ObserverId show_nested_tabs_observer;
    orion::ObserverId show_favicons_inside_tabs_observer;
    orion::ObserverId sidebar_page_observer;
    orion::ObserverId tab_layout_observer;
    orion::ObserverId workspace_windows_observer;
    guint bookmarks_search_debounce_id = 0;
    guint reading_list_search_debounce_id = 0;
    guint narrow_class_idle_id = 0;
    bool is_narrow = false;
    bool pending_narrow = false;

    // Workspace strip state
    std::vector<orion::WindowId> workspace_ids;
    orion::WindowId renaming_workspace_id{0};
    GtkWidget* renaming_pill_box = nullptr;
    GtkWidget* renaming_hidden_pill = nullptr;
    uint64_t workspace_reload_generation = 0;
    gulong workspace_window_id_handler_id = 0;
    guint workspace_scroll_idle_id = 0;
    guint workspace_snap_timer_id = 0;
    bool workspace_strip_hovered = false;
    cirruskit::Spring workspace_scroll_spring;
    guint workspace_scroll_tick_id = 0;
    gint64 workspace_scroll_last_us = 0;

    // 2-finger horizontal swipe across workspaces
    WorkspaceSwipeLock ws_swipe_lock = WorkspaceSwipeLock::None;
    double ws_swipe_accum_x = 0.0;
    double ws_swipe_accum_y = 0.0;
    double ws_swipe_dx = 0.0;
    bool ws_swipe_committed = false;
    guint ws_swipe_inactivity_timer_id = 0;
    cirruskit::Spring ws_nudge_spring;
    guint ws_nudge_tick_id = 0;
    gint64 ws_nudge_last_us = 0;
};

constexpr double kWorkspaceSwipeCommitPx = 52.0;
constexpr double kWorkspaceSwipeMaxSlidePx = 48.0;
constexpr double kWorkspaceSwipeEdgeMaxPx = 18.0;
constexpr guint kWorkspaceSwipeInactivityMs = 220;
constexpr cirruskit::SpringConfig kWorkspaceSpringConfig{420.0f, 34.0f, 1.0f};
constexpr int kSidebarNarrowThresholdPx = 148;

}

struct _Sidebar {
    GtkBox parent;

    GtkButton* sidebar_button;
    GtkMenuButton* sidebar_menu_button;

    SidebarButtonClickedCallback sidebar_button_clicked_cb;
    gpointer sidebar_button_clicked_cb_user_data;

    GtkButton* new_tab_button;
    GtkPopoverMenu* new_tab_button_popover_menu;

    GtkStack* page_stack;

    GtkBox* windows_page;
    GtkBox* tabs_page;
    GtkBox* bookmarks_page;
    GtkBox* reading_list_page;

    GtkEntry* bookmarks_entry;
    GtkEntry* reading_list_entry;

    GtkColumnView* bookmarks_columnview;
    GtkPopover* window_list_popover;
    GtkListView* tabs_list_view;
    GtkGridView* pinned_tabs_grid_view;
    GtkLabel* tabs_label;
    GtkListBox* windows_list_box;
    GtkListView* reading_list_list_view;
    GtkListView* windows_list_view;
    GtkLabel* sidebar_label;

    GtkPopoverMenu* windows_row_popover;
    GtkPopoverMenu* tabs_row_popover;
    GtkPopoverMenu* bookmarks_folder_popover_menu;
    GtkPopoverMenu* bookmarks_internal_folder_popover_menu;
    GtkPopoverMenu* bookmarks_bookmark_popover_menu;
    GtkPopoverMenu* bookmarks_column_view_popover_menu;
    GtkPopoverMenu* tabs_list_view_popover_menu;
    ReadingListToggleGroup* reading_list_toggle_group;

    GtkMenuButton* current_window_menu_button;
    GtkSelectionModel* pinned_tabs_selection;
    GtkSelectionModel* unpinned_tabs_selection;
    gboolean show_favicons_inside_tabs;

    // Classic chrome, hidden in the sidebar layout
    GtkBox* sidebar_top_box;
    GtkSeparator* tabs_top_separator;
    GtkBox* tab_groups_row;
    GtkSeparator* tab_groups_separator;
    GtkBox* tabs_label_row;

    // Sidebar layout (see sidebar_set_sidebar_layout)
    gboolean sidebar_layout;
    GtkBox* sidebar_layout_header;
    GtkButton* sidebar_header_new_tab_button;
    GtkBox* nav_host;
    GtkBox* address_host;
    GtkGrid* favorites_grid;
    GtkLabel* pinned_section_label;
    GtkBox* today_divider;
    GtkButton* sidebar_inline_new_tab_button;
    GtkBox* sidebar_layout_footer;
    GtkBox* space_dots_box;

    // Workspace pill strip, vertical overscroll, and 3-finger morphing tab indicator
    GtkScrolledWindow* workspace_strip_scrolled;
    OrionTabsTransformBin* workspace_strip_nudge_bin;
    GtkBox* workspace_strip_box;
    OrionTabsTransformBin* tabs_nudge_bin;
    GtkOverlay* tabs_morph_overlay;
    GtkWidget* tab_morph_indicator;
    GtkScrolledWindow* tabs_scrolled_window;
    OrionTabsTransformBin* tabs_overscroll_bin;

    CppWrapper cpp_wrapper;
};

G_DEFINE_TYPE(Sidebar, sidebar, GTK_TYPE_BOX)

static void
update_toolbar_item_label_visibility(Sidebar* self)
{
    MainWindow* win = orion::gtk::get_root_main_window((GTK_WIDGET(self)));
    if (!win) {
        orion::log_debug("update_toolbar_item_label_visibility: could not find root main window");
        return;
    }

    std::string toolbar_item_style_str = orion::gtk::get_string_action_state(G_ACTION_MAP(win), "toolbar-item-style");

    int64_t toolbar_item_style_num = 0;
    VERIFY_LOG(orion::str::try_parse_int64(toolbar_item_style_str, &toolbar_item_style_num));
    orion::settings::ToolbarItemStyle toolbar_item_style = orion::settings::ToolbarItemStyle(toolbar_item_style_num);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_setting(profile_id, orion::settings::tabs::tab_layout,
    [profile_id,self_weak,toolbar_item_style](orion::GetSettingReply<orion::settings::TabLayout> reply){
        VERIFY_LOG(reply.err);

        bool is_compact_tab_layout = (reply.value == orion::settings::TabLayout::compact);

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        Sidebar* self = APP_SIDEBAR(self_strong.get());

        gboolean show_label = !is_compact_tab_layout && 
            toolbar_item_style == orion::settings::ToolbarItemStyle::icon_and_text;
        gtk_widget_set_visible(GTK_WIDGET(self->sidebar_label), show_label);
    });
}

static void
update_toolbar_item_label_visibility_cb(GAction* action, GParamSpec* pspec, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    update_toolbar_item_label_visibility(self);
}

void
sidebar_set_sidebar_button_clicked_callback(Sidebar* self, SidebarButtonClickedCallback cb, gpointer user_data)
{
    self->sidebar_button_clicked_cb = cb;
    self->sidebar_button_clicked_cb_user_data = user_data;
}

static void
on_sidebar_button_clicked(GtkButton* button, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    if (self->sidebar_button_clicked_cb) {
        self->sidebar_button_clicked_cb(self->sidebar_button_clicked_cb_user_data);
    }
}

orion::settings::SidebarPage
sidebar_page_name_to_page_type(std::string page_name)
{
    if (page_name == "windows") {
        return orion::settings::SidebarPage::windows;
    } else if (page_name == "tabs") {
        return orion::settings::SidebarPage::tabs;
    } else if (page_name == "bookmarks") {
        return orion::settings::SidebarPage::bookmarks;
    } else if (page_name == "reading_list") {
        return orion::settings::SidebarPage::reading_list;
    } else {
        orion::log_warning("unknown page name: %s", page_name);
        return orion::settings::SidebarPage::bookmarks;
    }
}

static std::string
sidebar_page_type_to_page_name(orion::settings::SidebarPage page)
{
    switch (page) {
        case orion::settings::SidebarPage::windows:
            return "windows";
        case orion::settings::SidebarPage::tabs:
            return "tabs";
        case orion::settings::SidebarPage::bookmarks:
            return "bookmarks";
        case orion::settings::SidebarPage::reading_list:
            return "reading_list";
        default:
            orion::log_warning("unknown page type: %d", static_cast<int>(page));
            return "bookmarks";
    }
}

std::string
sidebar_page_type_to_toggle_action(orion::settings::SidebarPage page)
{
    switch (page) {
        case orion::settings::SidebarPage::windows:
            return "toggle-windows-sidebar";
        case orion::settings::SidebarPage::tabs:
            return "toggle-vertical-tabs-sidebar";
        case orion::settings::SidebarPage::bookmarks:
            return "toggle-bookmarks-sidebar";
        case orion::settings::SidebarPage::reading_list:
            return "toggle-reading-list-sidebar";
        default:
            orion::log_warning("unknown page type: %d", static_cast<int>(page));
            return "toggle-bookmarks-sidebar";
    }
}

void
sidebar_switch_to_page(Sidebar* self, const char* page_name)
{
    g_return_if_fail(APP_IS_SIDEBAR(self));
    gtk_stack_set_visible_child_name(self->page_stack, page_name);

    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);

    orion::gtk::set_string_action_state(G_ACTION_MAP(win), "sidebar-type", page_name);

    orion::settings::SidebarPage page = sidebar_page_name_to_page_type(page_name);
    
    global_core_api->set_setting(profile_id, orion::settings::appearance::sidebar_page, page,
        [self,page_name](orion::SetSettingReply<orion::settings::SidebarPage> reply){
            VERIFY_LOG(reply.err);
        });
}

const char*
sidebar_get_visible_page(Sidebar* self)
{
    g_return_val_if_fail(APP_IS_SIDEBAR(self), NULL);

    return gtk_stack_get_visible_child_name(self->page_stack);
}

static void
on_tabs_menu_button_clicked(GtkButton* button, gpointer user_data)
{
    AdwDialog* dialog = window_list_popover_new();
    adw_dialog_present(dialog, GTK_WIDGET(button));
}

void
sidebar_setup_tabs_lists(Sidebar* self, OrionWebviewTabView* tab_view)
{
    sidebar_tabs_list_view_setup_tabs_lists(self, tab_view);
    sidebar_layout_sections_on_tab_view_changed(self, tab_view);
}

static void sidebar_sync_all_tab_close_buttons(Sidebar* self);

void
sidebar_set_sidebar_layout(Sidebar* self, gboolean enabled)
{
    g_return_if_fail(APP_IS_SIDEBAR(self));

    self->sidebar_layout = enabled;

    GtkWidget* classic_only[] = {
        GTK_WIDGET(self->sidebar_top_box),
        GTK_WIDGET(self->tabs_top_separator),
        GTK_WIDGET(self->tab_groups_row),
        GTK_WIDGET(self->tab_groups_separator),
        GTK_WIDGET(self->tabs_label_row),
        GTK_WIDGET(self->new_tab_button),
    };
    for (GtkWidget* widget : classic_only) {
        gtk_widget_set_visible(widget, !enabled);
    }

    // Chrome-style full-height vertical tabs: top toggle header + workspace strip + tabs + ONE inline "+ New Tab" row
    gtk_widget_set_visible(GTK_WIDGET(self->sidebar_layout_header), enabled);
    gtk_widget_set_visible(GTK_WIDGET(self->workspace_strip_scrolled), enabled);
    gtk_widget_set_visible(GTK_WIDGET(self->sidebar_header_new_tab_button), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->sidebar_inline_new_tab_button), enabled);
    gtk_widget_set_visible(GTK_WIDGET(self->today_divider), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->sidebar_layout_footer), FALSE);

    if (enabled) {
        sidebar_refresh_workspaces(self);
    }

    // Pinned tabs: titled rows in the sidebar layout, a responsive up-to-6-column icon grid otherwise.
    // Change the bound that does not conflict first (min must not exceed max).
    if (enabled) {
        gtk_grid_view_set_min_columns(self->pinned_tabs_grid_view, 1);
        gtk_grid_view_set_max_columns(self->pinned_tabs_grid_view, 1);
    } else {
        gtk_grid_view_set_max_columns(self->pinned_tabs_grid_view, 6);
        gtk_grid_view_set_min_columns(self->pinned_tabs_grid_view, 1);
    }

    if (enabled) {
        sidebar_layout_sections_attach(self);
    } else {
        sidebar_layout_sections_detach(self);
    }
    sidebar_layout_sections_rebuild_pinned_rows(self);
    // Today leaves out tabs shown by favourite tiles, in this layout only
    sidebar_tabs_list_view_refilter(self);
    sidebar_sync_all_tab_close_buttons(self);
}

gboolean
sidebar_get_sidebar_layout(Sidebar* self)
{
    g_return_val_if_fail(APP_IS_SIDEBAR(self), FALSE);
    return self->sidebar_layout;
}

GtkBox*
sidebar_get_address_host(Sidebar* self)
{
    return self->address_host;
}

GtkBox*
sidebar_get_nav_host(Sidebar* self)
{
    return self->nav_host;
}

SidebarLayoutWidgets
sidebar_get_layout_widgets(Sidebar* self)
{
    return SidebarLayoutWidgets{
        .favorites_grid = self->favorites_grid,
        .space_dots_box = self->space_dots_box,
        .pinned_section_label = self->pinned_section_label,
        .pinned_tabs_grid_view = self->pinned_tabs_grid_view,
    };
}

void
sidebar_popdown_all_popovers(Sidebar* self)
{
    if (self->window_list_popover) {
        gtk_popover_popdown(self->window_list_popover);
    }
}

GtkColumnView*
sidebar_get_bookmarks_column_view(Sidebar* self)
{
    return self->bookmarks_columnview;
}

GtkPopoverMenu*
sidebar_get_bookmarks_internal_folder_popover_menu(Sidebar* self)
{
    return self->bookmarks_internal_folder_popover_menu;
}

void
sidebar_set_bookmarks_internal_folder_popover_menu(Sidebar* self, GtkPopoverMenu* popover_menu)
{
    self->bookmarks_internal_folder_popover_menu = popover_menu;
}


GtkPopoverMenu*
sidebar_get_bookmarks_folder_popover_menu(Sidebar* self)
{
    return self->bookmarks_folder_popover_menu;
}

void
sidebar_set_bookmarks_folder_popover_menu(Sidebar* self, GtkPopoverMenu* popover_menu)
{
    self->bookmarks_folder_popover_menu = popover_menu;
}

GtkPopoverMenu*
sidebar_get_bookmarks_bookmark_popover_menu(Sidebar* self)
{
    return self->bookmarks_bookmark_popover_menu;
}

GtkPopoverMenu*
sidebar_get_bookmarks_column_view_popover_menu(Sidebar* self)
{   
    return self->bookmarks_column_view_popover_menu;
}

void
sidebar_set_bookmarks_bookmark_popover_menu(Sidebar* self, GtkPopoverMenu* popover_menu)
{
    self->bookmarks_bookmark_popover_menu = popover_menu;
}

GtkMenuButton*
sidebar_get_current_window_menu_button(Sidebar* self)
{
    return self->current_window_menu_button;
}

GtkLabel*
sidebar_get_tabs_label(Sidebar* self)
{
    return self->tabs_label;
}

GtkSelectionModel*
sidebar_get_pinned_tabs_selection(Sidebar* self)
{
    return self->pinned_tabs_selection;
}

void
sidebar_set_pinned_tabs_selection(Sidebar* self, GtkSelectionModel* selection)
{
    self->pinned_tabs_selection = selection;
}

GtkSelectionModel*
sidebar_get_unpinned_tabs_selection(Sidebar* self)
{
    return self->unpinned_tabs_selection;
}

void
sidebar_set_unpinned_tabs_selection(Sidebar* self, GtkSelectionModel* selection)
{
    self->unpinned_tabs_selection = selection;
}

GtkPopoverMenu*
sidebar_get_tabs_list_view_popover_menu(Sidebar* self)
{
    return self->tabs_list_view_popover_menu;
}

GtkPopoverMenu*
sidebar_get_new_tab_button_popover_menu(Sidebar* self)
{
    return self->new_tab_button_popover_menu;
}

GtkListView*
sidebar_get_tabs_list_view(Sidebar* self)
{
    return self->tabs_list_view;
}

GtkGridView*
sidebar_get_pinned_tabs_grid_view(Sidebar* self)
{
    return self->pinned_tabs_grid_view;
}

GtkListView*
sidebar_get_unpinned_tabs_list_view(Sidebar* self)
{
    return self->tabs_list_view;
}

static void on_tabs_window_selection_list_view_map(GtkListView* windows_list_view, gpointer user_data);

static void
on_main_window_notify_window_id(MainWindow* win, GParamSpec* pspec, gpointer user_data)
{
    GtkListView* windows_list_view = GTK_LIST_VIEW(user_data);
    on_tabs_window_selection_list_view_map(windows_list_view, NULL);
}

static void
on_tabs_window_selection_list_view_unmap(GtkListView* windows_list_view, gpointer user_data)
{
    g_signal_handlers_disconnect_by_data(windows_list_view, user_data);
    GtkRoot* win = gtk_widget_get_root(GTK_WIDGET(windows_list_view));
    g_signal_handlers_disconnect_matched(win, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_main_window_notify_window_id, NULL);
}

static void
on_tabs_window_window_selection_model_window_selected(OrionWindowSelectionModel* model, guint pos, gpointer user_data)
{
    orion::log_verbose("sidebar: on_tabs_window_window_selection_model_window_selected: pos=%u", pos);
    WindowItem* item = WINDOW_ITEM(g_list_model_get_item(G_LIST_MODEL(model), pos));
    defer([item]{ g_object_unref(item); });
    MainWindow* current_win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(user_data)));
    orion::WindowId window_id = window_item_get_id(item);

    // window switch from Sidebar->Tabs is always in-place switch
    main_window_switch_to_window_id_in_place(current_win, window_id);
}

static void
tabs_window_selection_list_view_reload(GtkListView* view, orion::ProfileId profile_id, orion::WindowId this_window_id)
{
    orion::gtk::WeakRefWrapper view_weak(view);

    global_core_api->get_window_ids({.profile_id=profile_id},
        [this_window_id,view_weak](orion::GetWindowIdsReply reply){

        VERIFY_LOG(reply.err);
        global_core_api->get_windows(reply.ids, [this_window_id,view_weak](orion::GetWindowsReply reply){
            VERIFY_LOG(reply.err);

            auto view_strong = view_weak.lock();
            if (!view_strong) return;
            GtkListView* view = GTK_LIST_VIEW(view_strong.get());
            
            GListStore* store = g_list_store_new(G_TYPE_OBJECT);
            OrionWindowSelectionModel* selection = orion_window_selection_model_new(G_LIST_MODEL(store));
            size_t pos = 0;
            for(size_t i = 0; i<reply.windows.size(); i++)
            {
                WindowItem* item = window_item_new(reply.windows.at(i));
                defer([item]{ g_object_unref(item); });
                g_list_store_append(store, item);
                if(reply.windows.at(i).id == this_window_id) pos = i;
            }
            orion_window_selection_model_actual_select_item(selection, pos);
            
            g_signal_connect(selection, "window-selected", G_CALLBACK(on_tabs_window_window_selection_model_window_selected), view);
            gtk_list_view_set_model(view, GTK_SELECTION_MODEL(selection));
            g_object_unref(selection);
            g_object_unref(store);
        });
    });
}

static void
on_tabs_window_selection_list_view_map(GtkListView* view, gpointer user_data)
{
    orion::log_verbose("sidebar: on_tabs_window_selection_list_view_map");
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
    orion::WindowId this_window_id = main_window_get_window_id(win);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    tabs_window_selection_list_view_reload(view, profile_id, this_window_id);


    orion::ObserverId* old_observer_id = static_cast<orion::ObserverId*>(g_object_get_data(G_OBJECT(view), "windows-change-observer"));
    if(old_observer_id)
    {
        global_core_api->windows_change().remove_observer(*old_observer_id);
        delete old_observer_id;
    }

    orion::gtk::WeakRefWrapper view_weak(view);
    orion::ObserverId* observer_id = new orion::ObserverId;
    *observer_id = global_core_api->windows_change().add_observer([view_weak](const orion::WindowsChange& change){
        // Skip full spaces list rebuild when only selected_tab_id (or other non-list fields) changed.
        const bool list_relevant =
            !change.created.empty()
            || !change.deleted.empty()
            || change.updated_name
            || change.updated_icon_name
            || change.updated_seq_num
            || change.updated_is_tab_group
            || change.updated_is_private;
        if (!list_relevant) return;

        auto view_strong = view_weak.lock();
        if (!view_strong) return;
        GtkListView* view = GTK_LIST_VIEW(view_strong.get());

        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
        if (!win) return;
        orion::ProfileId profile_id = main_window_get_current_profile_id(win);
        orion::WindowId this_window_id = main_window_get_window_id(win);
        
        tabs_window_selection_list_view_reload(view, profile_id, this_window_id);
    });
    g_object_set_data(G_OBJECT(view), "windows-change-observer", observer_id);

    g_signal_handlers_disconnect_by_func(win, (void*)on_main_window_notify_window_id, view);
    g_signal_connect_object(win, "notify::window-id", G_CALLBACK(on_main_window_notify_window_id), view, G_CONNECT_AFTER);
    g_signal_connect_data(view, "unmap", G_CALLBACK(on_tabs_window_selection_list_view_unmap), view,
        [](gpointer data, GClosure* closure){
            orion::ObserverId* id = static_cast<orion::ObserverId*>(g_object_get_data(G_OBJECT(data), "windows-change-observer"));
            if(id)
            {
                g_object_set_data(G_OBJECT(data), "windows-change-observer", NULL);
                global_core_api->windows_change().remove_observer(*id);
                delete id;
            }
        }, G_CONNECT_DEFAULT);
}

static void
setup_context_menus(Sidebar* self)
{
	GtkBuilder* builder = gtk_builder_new_from_resource(GRESOURCE_PREFIX "/src/window/main_window/sidebar/context_menus.ui");

	orion::gtk::setup_context_menu(builder, GTK_WIDGET(self), &self->bookmarks_folder_popover_menu, "bookmarks_dialog_bookmark_folder_context_menu");
    orion::gtk::setup_context_menu(builder, GTK_WIDGET(self), &self->bookmarks_internal_folder_popover_menu, "bookmarks_dialog_bookmark_internal_folder_context_menu");
    orion::gtk::setup_context_menu(builder, GTK_WIDGET(self), &self->bookmarks_bookmark_popover_menu, "bookmarks_dialog_bookmark_context_menu");
    orion::gtk::setup_context_menu(builder, GTK_WIDGET(self), &self->bookmarks_column_view_popover_menu, "bookmarks_dialog_bookmarks_column_view_context_menu");

    orion::gtk::install_popover_window_clamp(GTK_POPOVER(self->bookmarks_folder_popover_menu), 0, 8);
    orion::gtk::install_popover_window_clamp(GTK_POPOVER(self->bookmarks_internal_folder_popover_menu), 0, 8);
    orion::gtk::install_popover_window_clamp(GTK_POPOVER(self->bookmarks_bookmark_popover_menu), 0, 8);
    orion::gtk::install_popover_window_clamp(GTK_POPOVER(self->bookmarks_column_view_popover_menu), 0, 8);

	g_object_unref(builder);
}

static gboolean on_workspace_scroll_tick(GtkWidget* widget, GdkFrameClock* frame_clock, gpointer user_data);

static void
workspace_stop_scroll_anim(Sidebar* self)
{
    if (self->cpp_wrapper.workspace_scroll_idle_id != 0) {
        g_source_remove(self->cpp_wrapper.workspace_scroll_idle_id);
        self->cpp_wrapper.workspace_scroll_idle_id = 0;
    }
    if (self->cpp_wrapper.workspace_snap_timer_id != 0) {
        g_source_remove(self->cpp_wrapper.workspace_snap_timer_id);
        self->cpp_wrapper.workspace_snap_timer_id = 0;
    }
    if (self->cpp_wrapper.workspace_scroll_tick_id != 0 && self->workspace_strip_scrolled) {
        gtk_widget_remove_tick_callback(
            GTK_WIDGET(self->workspace_strip_scrolled),
            self->cpp_wrapper.workspace_scroll_tick_id);
    }
    self->cpp_wrapper.workspace_scroll_tick_id = 0;
    self->cpp_wrapper.workspace_scroll_last_us = 0;
}

static void
workspace_spring_scroll_to(Sidebar* self, double desired)
{
    if (!self->workspace_strip_scrolled) return;
    GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(self->workspace_strip_scrolled);
    if (!hadj) return;

    const double lower = gtk_adjustment_get_lower(hadj);
    const double upper = gtk_adjustment_get_upper(hadj);
    const double page = gtk_adjustment_get_page_size(hadj);
    const double max_val = std::max(lower, upper - page);
    if (max_val <= lower + 0.5) return;

    const double clamped = std::clamp(desired, lower, max_val);
    const double cur = gtk_adjustment_get_value(hadj);
    if (std::fabs(clamped - cur) < 0.75) return;

    if (self->cpp_wrapper.workspace_scroll_tick_id != 0) {
        gtk_widget_remove_tick_callback(
            GTK_WIDGET(self->workspace_strip_scrolled),
            self->cpp_wrapper.workspace_scroll_tick_id);
        self->cpp_wrapper.workspace_scroll_tick_id = 0;
    }
    self->cpp_wrapper.workspace_scroll_spring.snap(static_cast<float>(cur));
    self->cpp_wrapper.workspace_scroll_spring.set_target(static_cast<float>(clamped), kWorkspaceSpringConfig);
    self->cpp_wrapper.workspace_scroll_last_us = 0;
    self->cpp_wrapper.workspace_scroll_tick_id = gtk_widget_add_tick_callback(
        GTK_WIDGET(self->workspace_strip_scrolled),
        on_workspace_scroll_tick,
        self,
        nullptr);
}

// Magnetically snaps the edge-to-edge workspace strip to the nearest clean pill alignment
// (accounting for the 10px inner scroll-content padding so no pill stops half-clipped).
static void
workspace_magnetic_snap(Sidebar* self)
{
    if (!self->workspace_strip_scrolled || !self->workspace_strip_box) return;
    if (!gtk_widget_get_mapped(GTK_WIDGET(self->workspace_strip_scrolled))) return;

    GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(self->workspace_strip_scrolled);
    if (!hadj) return;

    const double lower = gtk_adjustment_get_lower(hadj);
    const double upper = gtk_adjustment_get_upper(hadj);
    const double page = gtk_adjustment_get_page_size(hadj);
    const double max_val = std::max(lower, upper - page);
    if (max_val <= lower + 0.5) return;

    const double cur = gtk_adjustment_get_value(hadj);
    constexpr double kLeftPad = 0.0;
    constexpr double kRightPad = 10.0;

    // Candidate magnetic snap points: start edge (0), end edge (max_val),
    // and each workspace pill aligned cleanly flush-left or at the right inner inset.
    double best_target = cur;
    double best_dist = 1e9;

    auto consider = [&](double cand) {
        const double clamped = std::clamp(cand, lower, max_val);
        const double dist = std::fabs(clamped - cur);
        if (dist < best_dist) {
            best_dist = dist;
            best_target = clamped;
        }
    };

    consider(lower);
    consider(max_val);

    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->workspace_strip_box));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch))
    {
        if (!gtk_widget_get_visible(ch)) continue;
        graphene_rect_t rect{};
        if (!gtk_widget_compute_bounds(ch, GTK_WIDGET(self->workspace_strip_box), &rect)) continue;
        consider(static_cast<double>(rect.origin.x) - kLeftPad);
        if (static_cast<double>(rect.size.width) + kRightPad <= page) {
            consider(static_cast<double>(rect.origin.x + rect.size.width) + kRightPad - page);
        }
    }

    workspace_spring_scroll_to(self, best_target);
}

static gboolean
on_workspace_magnetic_snap_timeout(gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    self->cpp_wrapper.workspace_snap_timer_id = 0;
    workspace_magnetic_snap(self);
    return G_SOURCE_REMOVE;
}

static void
workspace_schedule_magnetic_snap(Sidebar* self, guint delay_ms)
{
    if (self->cpp_wrapper.workspace_snap_timer_id != 0) {
        g_source_remove(self->cpp_wrapper.workspace_snap_timer_id);
        self->cpp_wrapper.workspace_snap_timer_id = 0;
    }
    self->cpp_wrapper.workspace_snap_timer_id = g_timeout_add(
        delay_ms, on_workspace_magnetic_snap_timeout, self);
}

static void
on_workspace_strip_enter(GtkEventControllerMotion* /*ctrl*/, gdouble /*x*/, gdouble /*y*/, gpointer user_data)
{
    APP_SIDEBAR(user_data)->cpp_wrapper.workspace_strip_hovered = true;
}

static void
on_workspace_strip_leave(GtkEventControllerMotion* /*ctrl*/, gpointer user_data)
{
    APP_SIDEBAR(user_data)->cpp_wrapper.workspace_strip_hovered = false;
}

static void
on_workspace_strip_scroll_begin(GtkEventControllerScroll* /*ctrl*/, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    workspace_stop_scroll_anim(self);
}

static gboolean
on_workspace_strip_scroll(GtkEventControllerScroll* ctrl, gdouble dx, gdouble dy, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    if (!self->workspace_strip_scrolled) return FALSE;

    // Cancel any active snap spring while user is actively scrolling the strip
    if (self->cpp_wrapper.workspace_scroll_tick_id != 0) {
        gtk_widget_remove_tick_callback(
            GTK_WIDGET(self->workspace_strip_scrolled),
            self->cpp_wrapper.workspace_scroll_tick_id);
        self->cpp_wrapper.workspace_scroll_tick_id = 0;
    }

    // Support vertical mouse wheel scrolling horizontally over the spaces strip too
    GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
    if (ev && gdk_event_get_event_type(ev) == GDK_SCROLL) {
        if (gdk_scroll_event_is_stop(ev)) {
            workspace_schedule_magnetic_snap(self, 45);
            return FALSE;
        }
        GdkDevice* dev = gtk_event_controller_get_current_event_device(GTK_EVENT_CONTROLLER(ctrl));
        if (dev && gdk_device_get_source(dev) == GDK_SOURCE_MOUSE && std::fabs(dy) > 1e-4 && std::fabs(dx) < 1e-4) {
            GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(self->workspace_strip_scrolled);
            if (hadj) {
                const double lower = gtk_adjustment_get_lower(hadj);
                const double upper = gtk_adjustment_get_upper(hadj);
                const double page = gtk_adjustment_get_page_size(hadj);
                const double next = std::clamp(
                    gtk_adjustment_get_value(hadj) + dy * 42.0,
                    lower,
                    std::max(lower, upper - page));
                gtk_adjustment_set_value(hadj, next);
                workspace_schedule_magnetic_snap(self, 120);
                return TRUE;
            }
        }
    }

    workspace_schedule_magnetic_snap(self, 115);
    return FALSE;
}

static void
on_workspace_strip_scroll_end(GtkEventControllerScroll* /*ctrl*/, gpointer user_data)
{
    workspace_schedule_magnetic_snap(APP_SIDEBAR(user_data), 55);
}

static gboolean
on_workspace_scroll_tick(GtkWidget* /*widget*/, GdkFrameClock* frame_clock, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    if (!self->workspace_strip_scrolled) {
        self->cpp_wrapper.workspace_scroll_tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(self->workspace_strip_scrolled);
    if (!hadj) {
        self->cpp_wrapper.workspace_scroll_tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    const gint64 now_us = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->cpp_wrapper.workspace_scroll_last_us == 0) {
        self->cpp_wrapper.workspace_scroll_last_us = now_us;
        return G_SOURCE_CONTINUE;
    }

    const float dt = std::clamp(
        static_cast<float>(now_us - self->cpp_wrapper.workspace_scroll_last_us) / 1e6f,
        0.0005f, 0.05f);
    self->cpp_wrapper.workspace_scroll_last_us = now_us;

    self->cpp_wrapper.workspace_scroll_spring.step(dt);
    if (self->cpp_wrapper.workspace_scroll_spring.is_settled(0.35f, 0.8f)) {
        const float target = self->cpp_wrapper.workspace_scroll_spring.target;
        self->cpp_wrapper.workspace_scroll_spring.snap(target);
        gtk_adjustment_set_value(hadj, static_cast<double>(target));
        self->cpp_wrapper.workspace_scroll_tick_id = 0;
        self->cpp_wrapper.workspace_scroll_last_us = 0;
        return G_SOURCE_REMOVE;
    }

    gtk_adjustment_set_value(hadj, static_cast<double>(self->cpp_wrapper.workspace_scroll_spring.value));
    return G_SOURCE_CONTINUE;
}

static void
workspace_scroll_active_pill_into_view(Sidebar* self)
{
    if (!self->workspace_strip_scrolled || !self->workspace_strip_box) return;
    if (!gtk_widget_get_mapped(GTK_WIDGET(self->workspace_strip_scrolled))) return;

    GtkWidget* active_pill = nullptr;
    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->workspace_strip_box));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch))
    {
        if (gtk_widget_has_css_class(ch, "orion-workspace-pill") &&
            gtk_widget_has_css_class(ch, "active"))
        {
            active_pill = ch;
            break;
        }
    }
    if (!active_pill) return;

    GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(self->workspace_strip_scrolled);
    if (!hadj) return;

    graphene_rect_t rect{};
    if (!gtk_widget_compute_bounds(active_pill, GTK_WIDGET(self->workspace_strip_box), &rect)) {
        return;
    }

    const double lower = gtk_adjustment_get_lower(hadj);
    const double upper = gtk_adjustment_get_upper(hadj);
    const double page = gtk_adjustment_get_page_size(hadj);
    const double max_val = std::max(lower, upper - page);
    if (max_val <= lower + 0.5) return;

    const double cur = gtk_adjustment_get_value(hadj);
    constexpr double kLeftPad = 0.0;
    constexpr double kRightPad = 10.0;
    const double pill_left = static_cast<double>(rect.origin.x) - kLeftPad;
    const double pill_right = static_cast<double>(rect.origin.x + rect.size.width) + kRightPad;
    double desired = cur;
    if (pill_right - pill_left > page || pill_left < cur) {
        // When the active pill is wider than the narrow sidebar viewport, keep its left edge
        // visible ("Space…") rather than clipping the start of the title ("pace 2").
        desired = pill_left;
    } else if (pill_right > cur + page) {
        desired = std::min(pill_right - page, pill_left);
    }
    workspace_spring_scroll_to(self, desired);
}

static gboolean
on_workspace_scroll_idle(gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    self->cpp_wrapper.workspace_scroll_idle_id = 0;
    workspace_scroll_active_pill_into_view(self);
    return G_SOURCE_REMOVE;
}

static void
workspace_schedule_scroll_active(Sidebar* self)
{
    if (self->cpp_wrapper.workspace_scroll_idle_id != 0) {
        g_source_remove(self->cpp_wrapper.workspace_scroll_idle_id);
    }
    self->cpp_wrapper.workspace_scroll_idle_id = g_idle_add(on_workspace_scroll_idle, self);
}

static void
workspace_cancel_inline_rename(Sidebar* self)
{
    if (!self) return;
    GtkWidget* edit_box = self->cpp_wrapper.renaming_pill_box;
    GtkWidget* hidden_pill = self->cpp_wrapper.renaming_hidden_pill;
    self->cpp_wrapper.renaming_workspace_id = orion::WindowId(0);
    self->cpp_wrapper.renaming_pill_box = nullptr;
    self->cpp_wrapper.renaming_hidden_pill = nullptr;

    if (edit_box && self->workspace_strip_box &&
        gtk_widget_get_parent(edit_box) == GTK_WIDGET(self->workspace_strip_box))
    {
        gtk_box_remove(self->workspace_strip_box, edit_box);
    }
    if (hidden_pill && GTK_IS_WIDGET(hidden_pill)) {
        gtk_widget_set_visible(hidden_pill, TRUE);
    }
}

struct WorkspaceInlineRenameCtx {
    orion::gtk::WeakRefWrapper sidebar_weak;
    orion::WindowId window_id;
    std::string original_raw_name;
    GtkWidget* pill = nullptr;
    GtkWidget* label = nullptr;
    GtkWidget* edit_box = nullptr;
    GtkWidget* entry = nullptr;
    bool finished = false;
};

static void
workspace_finish_inline_rename(WorkspaceInlineRenameCtx* ctx, bool commit)
{
    if (!ctx || ctx->finished) return;
    ctx->finished = true;

    std::string new_name;
    if (commit && ctx->entry && GTK_IS_EDITABLE(ctx->entry)) {
        const char* raw = gtk_editable_get_text(GTK_EDITABLE(ctx->entry));
        new_name = raw ? raw : "";
        const auto first = new_name.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            new_name.clear();
        } else {
            const auto last = new_name.find_last_not_of(" \t\r\n");
            new_name = new_name.substr(first, last - first + 1);
        }
    }

    auto sb_strong = ctx->sidebar_weak.lock();
    Sidebar* sb = sb_strong ? APP_SIDEBAR(sb_strong.get()) : nullptr;

    if (commit && !new_name.empty() && new_name != ctx->original_raw_name) {
        if (ctx->label && GTK_IS_LABEL(ctx->label)) {
            gtk_label_set_text(GTK_LABEL(ctx->label), new_name.c_str());
            const int label_chars = static_cast<int>(g_utf8_strlen(new_name.c_str(), -1));
            gtk_label_set_width_chars(GTK_LABEL(ctx->label), std::clamp(label_chars, 2, 12));
        }
        if (ctx->pill && GTK_IS_WIDGET(ctx->pill)) {
            gtk_widget_set_tooltip_text(ctx->pill, new_name.c_str());
            g_object_set_data_full(
                G_OBJECT(ctx->pill),
                "orion-workspace-raw-name",
                g_strdup(new_name.c_str()),
                g_free);
            g_object_set_data_full(
                G_OBJECT(ctx->pill),
                "orion-workspace-display-name",
                g_strdup(new_name.c_str()),
                g_free);
        }

        orion::UpdateWindowQuery query{};
        query.id = ctx->window_id;
        query.name = new_name;
        query.update_name = true;
        global_core_api->update_window(query, [](orion::Error err) { VERIFY_LOG(err); });
    }

    if (sb) {
        workspace_cancel_inline_rename(sb);
    }
}

static void
workspace_start_inline_rename(Sidebar* self, orion::WindowId wid)
{
    if (!self || !self->workspace_strip_box) return;
    workspace_cancel_inline_rename(self);

    GtkWidget* target_pill = nullptr;
    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->workspace_strip_box));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch))
    {
        if (!gtk_widget_has_css_class(ch, "orion-workspace-pill")) continue;
        const orion::WindowId pill_id(
            static_cast<int64_t>(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(ch), "orion-workspace-window-id"))));
        if (pill_id == wid) {
            target_pill = ch;
            break;
        }
    }
    if (!target_pill) return;

    const char* raw_cstr = static_cast<const char*>(
        g_object_get_data(G_OBJECT(target_pill), "orion-workspace-raw-name"));
    const char* disp_cstr = static_cast<const char*>(
        g_object_get_data(G_OBJECT(target_pill), "orion-workspace-display-name"));
    GtkWidget* label_widget = static_cast<GtkWidget*>(
        g_object_get_data(G_OBJECT(target_pill), "orion-workspace-label"));
    const std::string raw_name = raw_cstr ? raw_cstr : "";
    const std::string initial_text = !raw_name.empty() ? raw_name : (disp_cstr ? disp_cstr : "");

    const std::string space_cls = orion::design::space_css_class(wid.value);

    GtkWidget* edit_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_add_css_class(edit_box, "orion-workspace-pill");
    gtk_widget_add_css_class(edit_box, "active");
    gtk_widget_add_css_class(edit_box, "orion-workspace-pill-renaming");
    gtk_widget_add_css_class(edit_box, space_cls.c_str());
    gtk_widget_set_valign(edit_box, GTK_ALIGN_CENTER);

    GtkWidget* dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(dot, "orion-workspace-dot");
    gtk_widget_add_css_class(dot, space_cls.c_str());
    gtk_widget_set_halign(dot, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(edit_box), dot);

    GtkWidget* entry = gtk_entry_new();
    gtk_widget_add_css_class(entry, "orion-workspace-rename-entry");
    gtk_entry_set_has_frame(GTK_ENTRY(entry), FALSE);
    gtk_editable_set_text(GTK_EDITABLE(entry), initial_text.c_str());
    gtk_editable_set_width_chars(GTK_EDITABLE(entry), 10);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(entry), 18);
    gtk_widget_set_valign(entry, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(edit_box), entry);

    auto* ctx = new WorkspaceInlineRenameCtx{
        .sidebar_weak = orion::gtk::WeakRefWrapper(self),
        .window_id = wid,
        .original_raw_name = raw_name,
        .pill = target_pill,
        .label = label_widget,
        .edit_box = edit_box,
        .entry = entry,
        .finished = false,
    };
    g_object_set_data_full(
        G_OBJECT(edit_box),
        "orion-workspace-rename-ctx",
        ctx,
        [](gpointer p) { delete static_cast<WorkspaceInlineRenameCtx*>(p); });

    g_signal_connect(entry, "activate", G_CALLBACK(+[](GtkEntry*, gpointer user_data) {
        workspace_finish_inline_rename(static_cast<WorkspaceInlineRenameCtx*>(user_data), true);
    }), ctx);

    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(+[](
        GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer user_data) -> gboolean {
        if (keyval == GDK_KEY_Escape) {
            workspace_finish_inline_rename(static_cast<WorkspaceInlineRenameCtx*>(user_data), false);
            return TRUE;
        }
        return FALSE;
    }), ctx);
    gtk_widget_add_controller(entry, key_ctrl);

    GtkEventController* focus_ctrl = gtk_event_controller_focus_new();
    g_signal_connect(focus_ctrl, "leave", G_CALLBACK(+[](GtkEventControllerFocus*, gpointer user_data) {
        workspace_finish_inline_rename(static_cast<WorkspaceInlineRenameCtx*>(user_data), true);
    }), ctx);
    gtk_widget_add_controller(entry, focus_ctrl);

    gtk_box_insert_child_after(self->workspace_strip_box, edit_box, target_pill);
    gtk_widget_set_visible(target_pill, FALSE);

    self->cpp_wrapper.renaming_workspace_id = wid;
    self->cpp_wrapper.renaming_pill_box = edit_box;
    self->cpp_wrapper.renaming_hidden_pill = target_pill;

    gtk_widget_grab_focus(entry);
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
}

static void
unparent_workspace_popover(GtkWidget* popover)
{
    if (popover && gtk_widget_get_parent(popover)) {
        gtk_widget_unparent(popover);
    }
}

static gboolean
unparent_workspace_popover_idle(gpointer popover)
{
    unparent_workspace_popover(GTK_WIDGET(popover));
    g_object_unref(popover);
    return G_SOURCE_REMOVE;
}

static void
on_workspace_popover_closed(GtkPopover* popover, gpointer /*user_data*/)
{
    g_idle_add(unparent_workspace_popover_idle, g_object_ref(popover));
}

static void
on_workspace_pill_destroy(GtkWidget* /*pill*/, gpointer popover)
{
    unparent_workspace_popover(GTK_WIDGET(popover));
}

static void
on_workspace_pill_primary_pressed(GtkGestureClick* gesture, gint n_press, gdouble /*x*/, gdouble /*y*/, gpointer user_data)
{
    if (n_press != 2) return;
    Sidebar* self = APP_SIDEBAR(user_data);
    GtkWidget* pill = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    if (!self || !pill) return;

    const orion::WindowId wid(
        static_cast<int64_t>(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(pill), "orion-workspace-window-id"))));
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    workspace_start_inline_rename(self, wid);
}

struct WorkspaceRenameActionData {
    orion::gtk::WeakRefWrapper sidebar_weak;
    orion::WindowId wid;
};

static gboolean
on_workspace_rename_idle(gpointer p)
{
    auto* id = static_cast<WorkspaceRenameActionData*>(p);
    if (auto sb_strong = id->sidebar_weak.lock()) {
        workspace_start_inline_rename(APP_SIDEBAR(sb_strong.get()), id->wid);
    }
    return G_SOURCE_REMOVE;
}

static void
on_workspace_rename_action_activate(GSimpleAction*, GVariant*, gpointer user_data)
{
    auto* d = static_cast<WorkspaceRenameActionData*>(user_data);
    auto* idle_data = new WorkspaceRenameActionData{d->sidebar_weak, d->wid};
    g_idle_add_full(
        G_PRIORITY_DEFAULT_IDLE,
        on_workspace_rename_idle,
        idle_data,
        [](gpointer p) { delete static_cast<WorkspaceRenameActionData*>(p); });
}

static void
on_workspace_pill_secondary_pressed(GtkGestureClick* gesture, gint /*n_press*/, gdouble x, gdouble y, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    GtkWidget* pill = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    if (!self || !pill) return;

    MainWindow* win = orion::gtk::get_root_main_window(pill);
    if (!win) return;

    const orion::WindowId wid(
        static_cast<int64_t>(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(pill), "orion-workspace-window-id"))));
    const bool is_private =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(pill), "orion-workspace-is-private")) != 0;

    GMenu* menu = g_menu_new();
    defer([menu] { g_object_unref(menu); });

    if (!is_private) {
        GMenu* rename_section = g_menu_new();
        defer([rename_section] { g_object_unref(rename_section); });

        g_menu_append(rename_section, _("Rename Space"), "space.rename");
        orion::gtk::menu_append_action_with_int64_target(
            rename_section, _("Edit Space…"), "win.edit-window-group", wid.value);
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(rename_section));
    }

    {
        GMenu* ops_section = g_menu_new();
        defer([ops_section] { g_object_unref(ops_section); });

        if (self->cpp_wrapper.workspace_ids.size() > 1) {
            orion::gtk::menu_append_action_with_int64_target(
                ops_section, _("Open in Separate Window"), "win.open-window-in-separate-window", wid.value);
        }
        orion::gtk::menu_append_action_with_int64_target(
            ops_section, _("Duplicate Space"), "win.duplicate-window", wid.value);
        orion::gtk::menu_append_action_with_int64_target(
            ops_section, _("Copy Tab Links"), "win.copy-tab-links-of-window", wid.value);
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(ops_section));
    }

    if (self->cpp_wrapper.workspace_ids.size() > 1) {
        GMenu* delete_section = g_menu_new();
        defer([delete_section] { g_object_unref(delete_section); });

        orion::gtk::menu_append_action_with_int64_target(
            delete_section, _("Delete Space…"), "win.delete-window", wid.value);
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(delete_section));
    }

    GtkWidget* popover = gtk_popover_menu_new_from_model_full(
        G_MENU_MODEL(menu), GTK_POPOVER_MENU_NESTED);
    gtk_widget_set_parent(popover, pill);

    if (!is_private) {
        GSimpleActionGroup* group = g_simple_action_group_new();
        GSimpleAction* rename_action = g_simple_action_new("rename", nullptr);
        auto* act_data = new WorkspaceRenameActionData{orion::gtk::WeakRefWrapper(self), wid};
        g_signal_connect_data(
            rename_action,
            "activate",
            G_CALLBACK(on_workspace_rename_action_activate),
            act_data,
            [](gpointer p, GClosure*) { delete static_cast<WorkspaceRenameActionData*>(p); },
            G_CONNECT_DEFAULT);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(rename_action));
        gtk_widget_insert_action_group(popover, "space", G_ACTION_GROUP(group));
        g_object_unref(rename_action);
        g_object_unref(group);
    }

    g_signal_connect(popover, "closed", G_CALLBACK(on_workspace_popover_closed), nullptr);
    g_signal_connect_object(pill, "destroy", G_CALLBACK(on_workspace_pill_destroy), popover, G_CONNECT_DEFAULT);

    GdkRectangle rect{static_cast<int>(x), static_cast<int>(y), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
    orion::gtk::install_popover_window_clamp(GTK_POPOVER(popover), 0, 8);
    orion::gtk::clamp_popover_to_window(GTK_POPOVER(popover), pill, 0, 8);
    gtk_popover_popup(GTK_POPOVER(popover));
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
}

static void
on_workspace_pill_clicked(GtkButton* button, gpointer /*user_data*/)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(button));
    if (!win) return;
    const orion::WindowId target_id(
        static_cast<int64_t>(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "orion-workspace-window-id"))));
    if (target_id != main_window_get_window_id(win)) {
        main_window_switch_to_window_id_in_place(win, target_id);
    }
}

static void
workspace_strip_populate(Sidebar* self, const std::vector<orion::WindowDto>& windows)
{
    if (!self->workspace_strip_box) return;
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return;

    workspace_cancel_inline_rename(self);

    const orion::WindowId current_id = main_window_get_window_id(win);

    self->cpp_wrapper.workspace_ids.clear();
    self->cpp_wrapper.workspace_ids.reserve(windows.size());

    while (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->workspace_strip_box))) {
        gtk_box_remove(self->workspace_strip_box, ch);
    }

    const bool is_private_win =
        (main_window_get_private_mode(win) == orion::PrivateMode::yes);

    // Keep the sidebar header clean when only the default unnamed "Main" space exists.
    // Once the user creates a second space or gives this space a custom name, show the pills.
    const bool show_space_pills = !is_private_win &&
        (windows.size() > 1 || (windows.size() == 1 && !windows[0].name.empty()));

    for (size_t i = 0; i < windows.size(); ++i) {
        const orion::WindowDto& w = windows[i];
        self->cpp_wrapper.workspace_ids.push_back(w.id);

        if (!show_space_pills) {
            continue;
        }

        const bool is_active = (w.id == current_id);
        std::string label_text = w.name;
        if (label_text.empty()) {
            label_text = (i == 0)
                ? std::string(_("Main"))
                : (std::string(_("Space ")) + std::to_string(i + 1));
        }

        GtkWidget* pill = gtk_button_new();
        gtk_widget_add_css_class(pill, "orion-workspace-pill");
        const std::string space_cls = orion::design::space_css_class(w.id.value);
        gtk_widget_add_css_class(pill, space_cls.c_str());
        if (is_active) {
            gtk_widget_add_css_class(pill, "active");
        }
        gtk_widget_set_valign(pill, GTK_ALIGN_CENTER);
        gtk_widget_set_focusable(pill, TRUE);
        gtk_widget_set_tooltip_text(pill, label_text.c_str());
        g_object_set_data(
            G_OBJECT(pill),
            "orion-workspace-window-id",
            GSIZE_TO_POINTER(static_cast<gsize>(w.id.value)));
        g_object_set_data(
            G_OBJECT(pill),
            "orion-workspace-is-private",
            GINT_TO_POINTER(w.is_private ? 1 : 0));
        g_object_set_data_full(
            G_OBJECT(pill),
            "orion-workspace-raw-name",
            g_strdup(w.name.c_str()),
            g_free);
        g_object_set_data_full(
            G_OBJECT(pill),
            "orion-workspace-display-name",
            g_strdup(label_text.c_str()),
            g_free);

        GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        gtk_widget_set_valign(inner, GTK_ALIGN_CENTER);

        GtkWidget* dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(dot, "orion-workspace-dot");
        gtk_widget_add_css_class(dot, space_cls.c_str());
        gtk_widget_set_halign(dot, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(inner), dot);

        GtkWidget* lbl = gtk_label_new(label_text.c_str());
        const int label_chars = static_cast<int>(g_utf8_strlen(label_text.c_str(), -1));
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(GTK_LABEL(lbl), std::clamp(label_chars, 2, 12));
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), 14);
        gtk_label_set_single_line_mode(GTK_LABEL(lbl), TRUE);
        gtk_box_append(GTK_BOX(inner), lbl);
        g_object_set_data(G_OBJECT(pill), "orion-workspace-label", lbl);

        gtk_button_set_child(GTK_BUTTON(pill), inner);
        g_signal_connect(pill, "clicked", G_CALLBACK(on_workspace_pill_clicked), nullptr);

        if (!w.is_private) {
            GtkGesture* dbl_click = gtk_gesture_click_new();
            gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(dbl_click), GDK_BUTTON_PRIMARY);
            gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(dbl_click), GTK_PHASE_CAPTURE);
            g_signal_connect(dbl_click, "pressed", G_CALLBACK(on_workspace_pill_primary_pressed), self);
            gtk_widget_add_controller(pill, GTK_EVENT_CONTROLLER(dbl_click));
        }

        GtkGesture* right_click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right_click), GDK_BUTTON_SECONDARY);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(right_click), GTK_PHASE_CAPTURE);
        g_signal_connect(right_click, "pressed", G_CALLBACK(on_workspace_pill_secondary_pressed), self);
        gtk_widget_add_controller(pill, GTK_EVENT_CONTROLLER(right_click));

        gtk_box_append(self->workspace_strip_box, pill);
    }

    if (!is_private_win) {
        GtkWidget* add_btn = gtk_button_new_from_icon_name("ph-plus-symbolic");
        gtk_widget_add_css_class(add_btn, "orion-workspace-add-btn");
        gtk_widget_set_valign(add_btn, GTK_ALIGN_CENTER);
        gtk_widget_set_focusable(add_btn, TRUE);
        gtk_widget_set_tooltip_text(add_btn, _("New Space"));
        gtk_actionable_set_action_name(GTK_ACTIONABLE(add_btn), "win.new-saved-window");
        gtk_box_append(self->workspace_strip_box, add_btn);
    }

    workspace_schedule_scroll_active(self);
}

static void
workspace_strip_sync_active_class(Sidebar* self)
{
    if (!self->workspace_strip_box) return;
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return;
    const orion::WindowId current_id = main_window_get_window_id(win);

    bool found = false;
    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->workspace_strip_box));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch))
    {
        if (!gtk_widget_has_css_class(ch, "orion-workspace-pill")) continue;
        const orion::WindowId wid(
            static_cast<int64_t>(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(ch), "orion-workspace-window-id"))));
        const bool active = (wid == current_id);
        if (active) {
            gtk_widget_add_css_class(ch, "active");
            found = true;
        } else {
            gtk_widget_remove_css_class(ch, "active");
        }
    }

    if (found) {
        workspace_schedule_scroll_active(self);
    } else if (self->cpp_wrapper.workspace_ids.size() == 1 &&
               self->cpp_wrapper.workspace_ids[0] == current_id) {
        // Default single unnamed "Main" space intentionally hides its pill.
        return;
    } else {
        sidebar_refresh_workspaces(self);
    }
}

void
sidebar_refresh_workspaces(Sidebar* self)
{
    g_return_if_fail(APP_IS_SIDEBAR(self));
    if (!self->workspace_strip_box) return;

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return;

    const std::vector<orion::WindowId> space_ids = main_window_get_space_ids(win);
    const uint64_t gen = ++self->cpp_wrapper.workspace_reload_generation;
    orion::gtk::WeakRefWrapper self_weak(self);

    sidebar_layout_refresh_space_dots(self);

    if (space_ids.empty()) {
        workspace_strip_populate(self, {});
        return;
    }

    global_core_api->get_windows(space_ids,
        [self_weak, gen, space_ids](orion::GetWindowsReply w_reply) {
            VERIFY_LOG(w_reply.err);
            if (w_reply.err) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            Sidebar* sb = APP_SIDEBAR(self_strong.get());
            if (sb->cpp_wrapper.workspace_reload_generation != gen) return;

            MainWindow* w = orion::gtk::get_root_main_window(GTK_WIDGET(sb));
            if (!w) return;

            std::vector<orion::WindowDto> ordered;
            std::vector<orion::WindowId> valid_ids;
            ordered.reserve(space_ids.size());
            valid_ids.reserve(space_ids.size());
            for (orion::WindowId sid : space_ids) {
                auto it = std::find_if(
                    w_reply.windows.begin(), w_reply.windows.end(),
                    [sid](const orion::WindowDto& dto) { return dto.id == sid; });
                if (it != w_reply.windows.end()) {
                    ordered.push_back(*it);
                    valid_ids.push_back(sid);
                }
            }
            if (valid_ids.size() != space_ids.size()) {
                main_window_prune_spaces(w, valid_ids);
            }
            workspace_strip_populate(sb, ordered);
        });
}

static void
on_workspace_main_window_notify_window_id(MainWindow* /*win*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    workspace_strip_sync_active_class(self);
}

// ---- 2-Finger Horizontal Swipe Across Workspaces ----

static void
workspace_apply_nudge(Sidebar* self, float nudge_x)
{
    if (self->tabs_nudge_bin) {
        orion_tabs_transform_bin_set_offset(
            self->tabs_nudge_bin, nudge_x, orion_tabs_transform_bin_get_offset_y(self->tabs_nudge_bin));
    }
    if (self->workspace_strip_nudge_bin) {
        orion_tabs_transform_bin_set_offset(
            self->workspace_strip_nudge_bin, nudge_x * 0.45f, 0.0f);
    }
}

static void
workspace_clear_swipe_timer(Sidebar* self)
{
    if (self->cpp_wrapper.ws_swipe_inactivity_timer_id != 0) {
        g_source_remove(self->cpp_wrapper.ws_swipe_inactivity_timer_id);
        self->cpp_wrapper.ws_swipe_inactivity_timer_id = 0;
    }
}

static void
workspace_stop_nudge_spring(Sidebar* self)
{
    if (self->cpp_wrapper.ws_nudge_tick_id != 0 && self->tabs_nudge_bin) {
        gtk_widget_remove_tick_callback(
            GTK_WIDGET(self->tabs_nudge_bin), self->cpp_wrapper.ws_nudge_tick_id);
    }
    self->cpp_wrapper.ws_nudge_tick_id = 0;
    self->cpp_wrapper.ws_nudge_last_us = 0;
}

static gboolean
on_workspace_nudge_spring_tick(GtkWidget* /*widget*/, GdkFrameClock* frame_clock, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    const gint64 now_us = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->cpp_wrapper.ws_nudge_last_us == 0) {
        self->cpp_wrapper.ws_nudge_last_us = now_us;
        return G_SOURCE_CONTINUE;
    }

    const float dt = std::clamp(
        static_cast<float>(now_us - self->cpp_wrapper.ws_nudge_last_us) / 1e6f,
        0.0005f, 0.05f);
    self->cpp_wrapper.ws_nudge_last_us = now_us;

    self->cpp_wrapper.ws_nudge_spring.step(dt);
    if (self->cpp_wrapper.ws_nudge_spring.is_settled(0.15f, 0.5f)) {
        self->cpp_wrapper.ws_nudge_spring.snap(0.0f);
        workspace_apply_nudge(self, 0.0f);
        self->cpp_wrapper.ws_nudge_tick_id = 0;
        self->cpp_wrapper.ws_nudge_last_us = 0;
        return G_SOURCE_REMOVE;
    }

    workspace_apply_nudge(self, self->cpp_wrapper.ws_nudge_spring.value);
    return G_SOURCE_CONTINUE;
}

static void
workspace_start_nudge_spring(Sidebar* self, float from_x)
{
    workspace_stop_nudge_spring(self);
    if (!self->tabs_nudge_bin || std::fabs(from_x) < 0.15f) {
        self->cpp_wrapper.ws_nudge_spring.snap(0.0f);
        workspace_apply_nudge(self, 0.0f);
        return;
    }
    self->cpp_wrapper.ws_nudge_spring.snap(from_x);
    self->cpp_wrapper.ws_nudge_spring.set_target(0.0f, kWorkspaceSpringConfig);
    self->cpp_wrapper.ws_nudge_last_us = 0;
    workspace_apply_nudge(self, from_x);
    self->cpp_wrapper.ws_nudge_tick_id = gtk_widget_add_tick_callback(
        GTK_WIDGET(self->tabs_nudge_bin),
        on_workspace_nudge_spring_tick,
        self,
        nullptr);
}

static bool
workspace_find_neighbor(Sidebar* self, bool want_next, orion::WindowId* out_target)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return false;
    const auto& ids = self->cpp_wrapper.workspace_ids;
    if (ids.size() <= 1) return false;

    const orion::WindowId cur = main_window_get_window_id(win);
    auto it = std::find(ids.begin(), ids.end(), cur);
    if (it == ids.end()) return false;

    const size_t idx = static_cast<size_t>(it - ids.begin());
    if (want_next) {
        if (idx + 1 >= ids.size()) return false;
        if (out_target) *out_target = ids[idx + 1];
        return true;
    }
    if (idx == 0) return false;
    if (out_target) *out_target = ids[idx - 1];
    return true;
}

static void
workspace_finish_swipe(Sidebar* self)
{
    workspace_clear_swipe_timer(self);
    const bool was_horizontal = (self->cpp_wrapper.ws_swipe_lock == WorkspaceSwipeLock::Horizontal);
    const bool committed = self->cpp_wrapper.ws_swipe_committed;
    const double dx = self->cpp_wrapper.ws_swipe_dx;

    self->cpp_wrapper.ws_swipe_lock = WorkspaceSwipeLock::None;
    self->cpp_wrapper.ws_swipe_accum_x = 0.0;
    self->cpp_wrapper.ws_swipe_accum_y = 0.0;
    self->cpp_wrapper.ws_swipe_dx = 0.0;
    self->cpp_wrapper.ws_swipe_committed = false;

    if (!was_horizontal) return;

    if (!committed && std::fabs(dx) >= kWorkspaceSwipeCommitPx) {
        const bool want_next = (dx > 0.0);
        orion::WindowId target_id{0};
        MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
        if (win && workspace_find_neighbor(self, want_next, &target_id)) {
            main_window_switch_to_window_id_in_place(win, target_id);
            workspace_start_nudge_spring(self, want_next ? 22.0f : -22.0f);
            return;
        }
    }

    if (!committed) {
        const float cur_nudge = self->tabs_nudge_bin
            ? orion_tabs_transform_bin_get_offset_x(self->tabs_nudge_bin)
            : 0.0f;
        workspace_start_nudge_spring(self, cur_nudge);
    }
}

static gboolean
on_workspace_swipe_inactivity_timeout(gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    self->cpp_wrapper.ws_swipe_inactivity_timer_id = 0;
    workspace_finish_swipe(self);
    return G_SOURCE_REMOVE;
}

static void
on_workspace_swipe_scroll_begin(GtkEventControllerScroll* /*ctrl*/, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    workspace_clear_swipe_timer(self);
    self->cpp_wrapper.ws_swipe_lock = WorkspaceSwipeLock::None;
    self->cpp_wrapper.ws_swipe_accum_x = 0.0;
    self->cpp_wrapper.ws_swipe_accum_y = 0.0;
    self->cpp_wrapper.ws_swipe_dx = 0.0;
    self->cpp_wrapper.ws_swipe_committed = false;
}

static gboolean
on_workspace_swipe_scroll(GtkEventControllerScroll* ctrl, gdouble dx, gdouble /*dy*/, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    if (!self->sidebar_layout) return FALSE;
    if (g_strcmp0(sidebar_get_visible_page(self), "tabs") != 0) return FALSE;
    // When the pointer is over the scrollable Spaces strip itself, let it scroll edge-to-edge
    // and magnetically snap instead of hijacking the horizontal scroll for workspace switching.
    if (self->cpp_wrapper.workspace_strip_hovered) return FALSE;

    GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
    if (!ev || gdk_event_get_event_type(ev) != GDK_SCROLL) return FALSE;

    const GdkModifierType mods = gdk_event_get_modifier_state(ev);
    if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) {
        return FALSE;
    }

    if (gdk_scroll_event_is_stop(ev)) {
        const bool was_horiz = (self->cpp_wrapper.ws_swipe_lock == WorkspaceSwipeLock::Horizontal);
        workspace_finish_swipe(self);
        return was_horiz ? TRUE : FALSE;
    }

    // Only react to continuous 2-finger touchpad scrolls
    if (gdk_scroll_event_get_direction(ev) != GDK_SCROLL_SMOOTH ||
        gdk_scroll_event_get_unit(ev) != GDK_SCROLL_UNIT_SURFACE)
    {
        return FALSE;
    }

    double raw_dx = dx;
    double raw_dy = 0.0;
    gdk_scroll_event_get_deltas(ev, &raw_dx, &raw_dy);

    if (self->cpp_wrapper.ws_swipe_committed) {
        workspace_clear_swipe_timer(self);
        self->cpp_wrapper.ws_swipe_inactivity_timer_id = g_timeout_add(
            kWorkspaceSwipeInactivityMs, on_workspace_swipe_inactivity_timeout, self);
        return TRUE;
    }

    if (self->cpp_wrapper.ws_swipe_lock == WorkspaceSwipeLock::Vertical) {
        return FALSE;
    }

    self->cpp_wrapper.ws_swipe_accum_x += raw_dx;
    self->cpp_wrapper.ws_swipe_accum_y += raw_dy;

    if (self->cpp_wrapper.ws_swipe_lock == WorkspaceSwipeLock::None) {
        const double ax = std::fabs(self->cpp_wrapper.ws_swipe_accum_x);
        const double ay = std::fabs(self->cpp_wrapper.ws_swipe_accum_y);
        if (ay > 8.0 && ay > ax * 0.85) {
            self->cpp_wrapper.ws_swipe_lock = WorkspaceSwipeLock::Vertical;
            return FALSE;
        }
        if (ax >= 6.0 && ay <= ax * 0.85) {
            self->cpp_wrapper.ws_swipe_lock = WorkspaceSwipeLock::Horizontal;
            workspace_stop_nudge_spring(self);
        } else {
            return FALSE;
        }
    }

    if (std::fabs(raw_dy) > std::fabs(raw_dx) * 0.85 && std::fabs(self->cpp_wrapper.ws_swipe_dx) < 4.0) {
        return FALSE;
    }

    self->cpp_wrapper.ws_swipe_dx += raw_dx;

    const bool want_next = (self->cpp_wrapper.ws_swipe_dx > 0.0);
    orion::WindowId target_id{0};
    const bool has_neighbor = workspace_find_neighbor(self, want_next, &target_id);

    double visual_x = 0.0;
    if (has_neighbor) {
        visual_x = std::clamp(-self->cpp_wrapper.ws_swipe_dx * 0.65, -kWorkspaceSwipeMaxSlidePx, kWorkspaceSwipeMaxSlidePx);
    } else {
        const double raw = -self->cpp_wrapper.ws_swipe_dx * 0.45;
        visual_x = (kWorkspaceSwipeEdgeMaxPx * raw) / (kWorkspaceSwipeEdgeMaxPx + std::fabs(raw));
    }
    workspace_apply_nudge(self, static_cast<float>(visual_x));

    workspace_clear_swipe_timer(self);
    self->cpp_wrapper.ws_swipe_inactivity_timer_id = g_timeout_add(
        kWorkspaceSwipeInactivityMs, on_workspace_swipe_inactivity_timeout, self);

    if (has_neighbor && std::fabs(self->cpp_wrapper.ws_swipe_dx) >= kWorkspaceSwipeCommitPx) {
        self->cpp_wrapper.ws_swipe_committed = true;
        if (MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self))) {
            main_window_switch_to_window_id_in_place(win, target_id);
        }
        workspace_start_nudge_spring(self, want_next ? 22.0f : -22.0f);
    }

    return TRUE;
}

static void
on_workspace_swipe_scroll_end(GtkEventControllerScroll* /*ctrl*/, gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    workspace_finish_swipe(self);
}

static void
sidebar_dispose(GObject* gobject)
{
    Sidebar* self = APP_SIDEBAR(gobject);
    workspace_stop_scroll_anim(self);
    workspace_clear_swipe_timer(self);
    workspace_stop_nudge_spring(self);
    global_core_api->windows_change().clear_observer(&self->cpp_wrapper.workspace_windows_observer);
    if (self->cpp_wrapper.bookmarks_search_debounce_id != 0) {
        g_source_remove(self->cpp_wrapper.bookmarks_search_debounce_id);
        self->cpp_wrapper.bookmarks_search_debounce_id = 0;
    }
    if (self->cpp_wrapper.reading_list_search_debounce_id != 0) {
        g_source_remove(self->cpp_wrapper.reading_list_search_debounce_id);
        self->cpp_wrapper.reading_list_search_debounce_id = 0;
    }
    if (self->cpp_wrapper.narrow_class_idle_id != 0) {
        g_source_remove(self->cpp_wrapper.narrow_class_idle_id);
        self->cpp_wrapper.narrow_class_idle_id = 0;
    }
    G_OBJECT_CLASS(sidebar_parent_class)->dispose(gobject);
}

static void
sidebar_finalize(GObject* gobject)
{
    Sidebar* self = APP_SIDEBAR(gobject);
    G_OBJECT_CLASS(sidebar_parent_class)->finalize(gobject);

    std::destroy_at(&self->cpp_wrapper);
}

void
sidebar_deactivate_other_page_toggles(Sidebar* self, const char* action_name)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;

    const char* all_actions[] = {
        "toggle-windows-sidebar", 
        "toggle-vertical-tabs-sidebar",
        "toggle-bookmarks-sidebar",
        "toggle-reading-list-sidebar",
    };

    // Disable all other page toggles
    for (const char* action : all_actions) {
        if (strcmp(action, action_name) != 0) {
            orion::gtk::set_boolean_action_state(G_ACTION_MAP(win), action, FALSE);
        }
    }
}

static void
sidebar_setup_settings(Sidebar* self)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper self_weak(self);

    {
        auto handler = [win_weak](bool new_value){
            auto win_strong = win_weak.lock();
            if (!win_strong) return;
            MainWindow* win = MAIN_WINDOW(win_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(win), "show-nested-tabs");
            g_action_change_state(action, g_variant_new_boolean(new_value));
        };

        global_core_api->get_setting(profile_id, orion::settings::tabs::show_nested_vertical_tabs,
            [handler](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);
                handler(reply.value);
            });

        self->cpp_wrapper.show_nested_tabs_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::tabs::show_nested_vertical_tabs,
            [handler,profile_id](orion::SingleSettingChange<bool> change){
                if (change.profile_id != profile_id) return;
                handler(change.new_value);
            });
    }
    {
        auto handler = [win_weak](bool new_value){
            auto win_strong = win_weak.lock();
            if (!win_strong) return;
            MainWindow* win = MAIN_WINDOW(win_strong.get());
            
            GAction* action = g_action_map_lookup_action(G_ACTION_MAP(win), "show-favicons-inside-tabs");
            g_action_change_state(action, g_variant_new_boolean(new_value));
        };

        global_core_api->get_setting(profile_id, orion::settings::tabs::show_favicons_inside_tabs,
            [handler](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);
                handler(reply.value);
            });

        self->cpp_wrapper.show_favicons_inside_tabs_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::tabs::show_favicons_inside_tabs,
            [handler,profile_id](orion::SingleSettingChange<bool> change){
                if (change.profile_id != profile_id) return;
                handler(change.new_value);
            });
    }
    {
        global_core_api->get_setting(profile_id, orion::settings::appearance::sidebar_page,
            [self_weak](orion::GetSettingReply<orion::settings::SidebarPage> reply){
                VERIFY_LOG(reply.err);
                auto self_strong = self_weak.lock();
                if(!self_strong) return;
                Sidebar* self = APP_SIDEBAR(self_strong.get());
                
                std::string page_name = sidebar_page_type_to_page_name(reply.value);
                gtk_widget_activate_action(GTK_WIDGET(self), "win.sidebar-type", "s", page_name.c_str());

                MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
                if (!win) return;

                orion::gtk::set_string_action_state(G_ACTION_MAP(win), "sidebar-type", page_name.c_str());
                std::string toggle_action = sidebar_page_type_to_toggle_action(reply.value);

                sidebar_deactivate_other_page_toggles(self, toggle_action.c_str());
                orion::gtk::set_boolean_action_state(G_ACTION_MAP(win), toggle_action.c_str(), TRUE);
            }
        );

        self->cpp_wrapper.sidebar_page_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::appearance::sidebar_page,
            [self_weak,profile_id](orion::SingleSettingChange<orion::settings::SidebarPage> change){
                if (change.profile_id != profile_id) return;
                auto self_strong = self_weak.lock();
                if (!self_strong) return;
                Sidebar* self = APP_SIDEBAR(self_strong.get());
                MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
                if (!win) return;

                std::string page_name = sidebar_page_type_to_page_name(change.new_value);
                orion::gtk::set_string_action_state(G_ACTION_MAP(win), "sidebar-type", page_name.c_str());
                std::string toggle_action = sidebar_page_type_to_toggle_action(change.new_value);

                sidebar_deactivate_other_page_toggles(self, toggle_action.c_str());
                orion::gtk::set_boolean_action_state(G_ACTION_MAP(win), toggle_action.c_str(), TRUE);
            }
        );

        self->cpp_wrapper.tab_layout_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::tabs::tab_layout,
        [self_weak,profile_id](orion::SingleSettingChange<orion::settings::TabLayout> change){
            if (change.profile_id != profile_id) return;

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            Sidebar* self = APP_SIDEBAR(self_strong.get());
            
            update_toolbar_item_label_visibility(self);
        });

        update_toolbar_item_label_visibility(self);
    }
}

static void
sidebar_realize(Sidebar* self, gpointer user_data)
{
    (void)user_data;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    g_signal_connect_data(self->new_tab_button, "clicked", G_CALLBACK(on_new_tab_button_clicked), win, NULL, G_CONNECT_SWAPPED);

    orion::gtk::WeakRefWrapper self_weak(self);

    sidebar_setup_settings(self);

    global_core_api->windows_change().clear_observer(&self->cpp_wrapper.workspace_windows_observer);
    self->cpp_wrapper.workspace_windows_observer = global_core_api->windows_change().add_observer(
        [self_weak](const orion::WindowsChange& change) {
            const bool list_relevant =
                !change.deleted.empty()
                || change.updated_name
                || change.updated_icon_name
                || change.updated_seq_num
                || change.updated_is_tab_group
                || change.updated_is_private;
            if (!list_relevant) return;

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            Sidebar* sb = APP_SIDEBAR(self_strong.get());
            MainWindow* root_win = orion::gtk::get_root_main_window(GTK_WIDGET(sb));
            if (!root_win) return;

            const auto& owned_spaces = main_window_get_space_ids(root_win);
            auto affects_owned = [&](const auto& list) {
                for (const auto& item : list) {
                    if (std::find(owned_spaces.begin(), owned_spaces.end(), item.id) != owned_spaces.end()) {
                        return true;
                    }
                }
                return false;
            };
            if (!affects_owned(change.deleted) && !affects_owned(change.updated)) {
                return;
            }
            sidebar_refresh_workspaces(sb);
        });

    if (win) {
        if (self->cpp_wrapper.workspace_window_id_handler_id != 0 &&
            g_signal_handler_is_connected(win, self->cpp_wrapper.workspace_window_id_handler_id)) {
            g_signal_handler_disconnect(win, self->cpp_wrapper.workspace_window_id_handler_id);
        }
        self->cpp_wrapper.workspace_window_id_handler_id = g_signal_connect_object(
            win,
            "notify::window-id",
            G_CALLBACK(on_workspace_main_window_notify_window_id),
            self,
            G_CONNECT_AFTER);
    }

    sidebar_refresh_workspaces(self);
}

static void
sidebar_unrealize(Sidebar* self, gpointer user_data)
{
    (void)user_data;
    workspace_stop_scroll_anim(self);
    workspace_clear_swipe_timer(self);
    workspace_stop_nudge_spring(self);
    workspace_apply_nudge(self, 0.0f);
    if (self->cpp_wrapper.narrow_class_idle_id != 0) {
        g_source_remove(self->cpp_wrapper.narrow_class_idle_id);
        self->cpp_wrapper.narrow_class_idle_id = 0;
    }
    global_core_api->windows_change().clear_observer(&self->cpp_wrapper.workspace_windows_observer);
    global_core_api->single_setting_change().clear_observer(&self->cpp_wrapper.show_nested_tabs_observer);
    global_core_api->single_setting_change().clear_observer(&self->cpp_wrapper.show_favicons_inside_tabs_observer);
    global_core_api->single_setting_change().clear_observer(&self->cpp_wrapper.sidebar_page_observer);
    global_core_api->single_setting_change().clear_observer(&self->cpp_wrapper.tab_layout_observer);
    sidebar_layout_sections_detach(self);
}

static constexpr guint k_sidebar_search_debounce_ms = 150;

static gboolean
on_reading_list_search_debounce_timeout(gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    sidebar->cpp_wrapper.reading_list_search_debounce_id = 0;

    const char* text = gtk_editable_get_text(GTK_EDITABLE(sidebar->reading_list_entry));
    std::string text_str(text ? text : "");
    orion::log_debug("on_reading_list_entry_changed: text: '%s'", text_str.c_str());

    bool show_read = get_sidebar_readinglist_show_read(sidebar);
    if (text_str.length() > 0) {
        reading_list_list_view_refetch_data(sidebar->reading_list_list_view, text_str, show_read);
    } else {
        reading_list_list_view_refetch_data(sidebar->reading_list_list_view, "", show_read);
    }
    return G_SOURCE_REMOVE;
}

static void
on_reading_list_entry_changed(GtkEditable* /*editable*/, gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    if (sidebar->cpp_wrapper.reading_list_search_debounce_id != 0) {
        g_source_remove(sidebar->cpp_wrapper.reading_list_search_debounce_id);
    }
    sidebar->cpp_wrapper.reading_list_search_debounce_id = g_timeout_add(
        k_sidebar_search_debounce_ms,
        on_reading_list_search_debounce_timeout,
        sidebar);
}

static gboolean
on_bookmarks_search_debounce_timeout(gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    sidebar->cpp_wrapper.bookmarks_search_debounce_id = 0;

    const char* text = gtk_editable_get_text(GTK_EDITABLE(sidebar->bookmarks_entry));
    std::string text_str(text ? text : "");
    orion::log_debug("on_bookmarks_entry_changed: text: '%s'", text_str.c_str());
    if (text_str.length() > 0) {
        sidebar_bookmarks_column_view_map_flat_query(sidebar->bookmarks_columnview, sidebar, std::move(text_str));
    } else {
        sidebar_bookmarks_column_view_map(sidebar->bookmarks_columnview, sidebar);
    }
    return G_SOURCE_REMOVE;
}

static void
on_bookmarks_entry_changed(GtkEditable* /*editable*/, gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    if (sidebar->cpp_wrapper.bookmarks_search_debounce_id != 0) {
        g_source_remove(sidebar->cpp_wrapper.bookmarks_search_debounce_id);
    }
    sidebar->cpp_wrapper.bookmarks_search_debounce_id = g_timeout_add(
        k_sidebar_search_debounce_ms,
        on_bookmarks_search_debounce_timeout,
        sidebar);
}
/*
static void
callback(GtkColumnView* bookmarks_columnview, gpointer user_data){
    sidebar_bookmarks_column_view_map_flat_query(bookmarks_columnview, NULL, "");
}
*/

static void
on_toggle_group_active_changed(AdwToggleGroup *group, GParamSpec *pspec, Sidebar *self)
{
    guint index = adw_toggle_group_get_active(group);
    if (index == GTK_INVALID_LIST_POSITION) {
        orion::log_debug("No toggle selected");
        return;
    }
    switch (index)
    {
    case 0://All
        reading_list_list_view_refetch_data(self->reading_list_list_view, get_sidebar_readinglist_query(self), true);
        break;
    case 1://Unread
        reading_list_list_view_refetch_data(self->reading_list_list_view, get_sidebar_readinglist_query(self), false);
        break;
    default:
        break;
    }
}

bool
get_sidebar_readinglist_show_read(Sidebar* self){
    guint index = adw_toggle_group_get_active(ADW_TOGGLE_GROUP(reading_list_toggle_group_get_unread_toggle_group(self->reading_list_toggle_group)));
    if (index == GTK_INVALID_LIST_POSITION) {
        orion::log_debug("No toggle selected");
        return true;// What can we do D:
    }

    switch (index)
    {
    case 0://All
        return true;
        break;
    case 1://Unread
        return false;
        break;
    default:
        return true;// What can we do D:
        break;
    }
}

std::string
get_sidebar_readinglist_query(Sidebar* self){
    const char *text = gtk_editable_get_text(GTK_EDITABLE(self->reading_list_entry));
    return std::string(text);
}

bool
sidebar_get_show_favicons_inside_tabs(Sidebar* self)
{
    return self->show_favicons_inside_tabs;
}

void
sidebar_set_mini_toolbar_enabled(Sidebar* self, bool enabled)
{
    auto add_or_remove_func = enabled
        ? gtk_widget_add_css_class
        : gtk_widget_remove_css_class;

    add_or_remove_func(GTK_WIDGET(self->sidebar_button), "mini-toolbar-icon-button");
    add_or_remove_func(GTK_WIDGET(self->sidebar_menu_button), "mini-toolbar-menu-button");
}

static void
sidebar_focus_active_webview(Sidebar* self)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return;
    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!content) {
        gtk_window_set_focus(GTK_WINDOW(win), nullptr);
        return;
    }
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(content)) {
        if (gtk_widget_get_mapped(GTK_WIDGET(webview)) &&
            gtk_widget_grab_focus(GTK_WIDGET(webview))) {
            return;
        }
    }
#endif
    if (!gtk_widget_grab_focus(GTK_WIDGET(content))) {
        gtk_window_set_focus(GTK_WINDOW(win), nullptr);
    }
}

static gboolean
on_sidebar_key_pressed(
    GtkEventControllerKey* /*controller*/,
    guint keyval,
    guint /*keycode*/,
    GdkModifierType /*state*/,
    gpointer user_data)
{
    if (keyval != GDK_KEY_Escape) {
        return FALSE;
    }

    Sidebar* self = APP_SIDEBAR(user_data);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) {
        return FALSE;
    }

    GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(win));
    if (!focus) {
        return FALSE;
    }

    // Never intercept Escape from popovers or the address entry when hosted inside sidebar
    if (gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER) != nullptr ||
        gtk_widget_get_ancestor(focus, ORION_ADDRESS_ENTRY_TYPE) != nullptr ||
        ORION_IS_ADDRESS_ENTRY(focus) ||
        (self->address_host &&
         (focus == GTK_WIDGET(self->address_host) ||
          gtk_widget_is_ancestor(focus, GTK_WIDGET(self->address_host))))) {
        return FALSE;
    }

    auto try_clear_search_entry = [focus](GtkEntry* entry) -> gboolean {
        if (!entry) return FALSE;
        GtkWidget* ew = GTK_WIDGET(entry);
        if (focus == ew || gtk_widget_is_ancestor(focus, ew)) {
            const char* text = gtk_editable_get_text(GTK_EDITABLE(entry));
            if (text && text[0] != '\0') {
                gtk_editable_set_text(GTK_EDITABLE(entry), "");
                return TRUE;
            }
        }
        return FALSE;
    };

    if (try_clear_search_entry(self->bookmarks_entry) ||
        try_clear_search_entry(self->reading_list_entry)) {
        return TRUE;
    }

    sidebar_focus_active_webview(self);
    return TRUE;
}

static OrionTabAnimBox*
find_focused_tab_anim_box(GtkWidget* list_widget, GtkWidget* focus)
{
    if (focus && (focus == list_widget || gtk_widget_is_ancestor(focus, list_widget))) {
        if (ORION_IS_TAB_ANIM_BOX(focus)) {
            return ORION_TAB_ANIM_BOX(focus);
        }
        if (GtkWidget* ancestor = gtk_widget_get_ancestor(focus, ORION_TYPE_TAB_ANIM_BOX)) {
            return ORION_TAB_ANIM_BOX(ancestor);
        }
        for (GtkWidget* ch = gtk_widget_get_first_child(focus); ch != nullptr; ch = gtk_widget_get_next_sibling(ch)) {
            if (ORION_IS_TAB_ANIM_BOX(ch)) {
                return ORION_TAB_ANIM_BOX(ch);
            }
        }
    }

    GtkSelectionModel* model = nullptr;
    if (GTK_IS_LIST_VIEW(list_widget)) {
        model = gtk_list_view_get_model(GTK_LIST_VIEW(list_widget));
    } else if (GTK_IS_GRID_VIEW(list_widget)) {
        model = gtk_grid_view_get_model(GTK_GRID_VIEW(list_widget));
    }
    if (!model) return nullptr;

    GtkBitset* sel = gtk_selection_model_get_selection(model);
    defer([sel]{ gtk_bitset_unref(sel); });
    if (!gtk_bitset_get_size(sel)) return nullptr;
    guint pos = gtk_bitset_get_nth(sel, 0);
    gpointer item = g_list_model_get_item(G_LIST_MODEL(model), pos);
    if (!item) return nullptr;
    defer([item]{ g_object_unref(item); });
    if (!ADW_IS_TAB_PAGE(item)) return nullptr;
    AdwTabPage* target_page = ADW_TAB_PAGE(item);

    for (GtkWidget* row_holder = gtk_widget_get_first_child(list_widget);
         row_holder != nullptr;
         row_holder = gtk_widget_get_next_sibling(row_holder)) {
        GtkWidget* ch = gtk_widget_get_first_child(row_holder);
        if (ch && ORION_IS_TAB_ANIM_BOX(ch) &&
            orion_tab_anim_box_get_page(ORION_TAB_ANIM_BOX(ch)) == target_page) {
            return ORION_TAB_ANIM_BOX(ch);
        }
    }
    return nullptr;
}

static gboolean
on_sidebar_tab_list_key_pressed(
    GtkEventControllerKey* controller,
    guint keyval,
    guint /*keycode*/,
    GdkModifierType state,
    gpointer user_data)
{
    const bool is_context_key =
        (keyval == GDK_KEY_Menu) ||
        (keyval == GDK_KEY_F10 && (state & GDK_SHIFT_MASK) != 0);
    if (!is_context_key) {
        return FALSE;
    }

    Sidebar* self = APP_SIDEBAR(user_data);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return FALSE;

    GtkWidget* list_widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
    GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(win));
    OrionTabAnimBox* anim_box = find_focused_tab_anim_box(list_widget, focus);
    if (!anim_box) return FALSE;

    AdwTabPage* page = orion_tab_anim_box_get_page(anim_box);
    GtkWidget* row = orion_tab_anim_box_unwrap(GTK_WIDGET(anim_box));
    if (!page || !row) return FALSE;

    GtkWidget* popover = gtk_widget_get_last_child(row);
    if (!popover || !GTK_IS_POPOVER_MENU(popover)) return FALSE;

    GtkWidget* page_child = adw_tab_page_get_child(page);
    if (!page_child || !ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) return FALSE;
    orion::TabId tab_id = orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(page_child));

    const int w = gtk_widget_get_width(row);
    const int h = gtk_widget_get_height(row);
    GdkRectangle rect = {.x = std::max(1, w / 2), .y = std::max(1, h / 2), .width = 1, .height = 1};

    orion::GetOtherTabIdsQuery other_tab_ids_query{};
    other_tab_ids_query.exclude_tab_id = tab_id;

    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper tab_page_weak(page);
    orion::gtk::WeakRefWrapper popover_weak(popover);

    global_core_api->get_other_tab_ids(other_tab_ids_query,
        [win_weak, tab_page_weak, popover_weak, rect](orion::GetOtherTabIdsReply reply) {
            VERIFY_LOG(reply.err);
            auto win_strong = win_weak.lock();
            if (!win_strong) return;
            MainWindow* w_ptr = MAIN_WINDOW(win_strong.get());

            auto tab_page_strong = tab_page_weak.lock();
            if (!tab_page_strong) return;
            AdwTabPage* tab_page = ADW_TAB_PAGE(tab_page_strong.get());

            OrionWebviewTabView* orion_tv = main_window_get_webview_tab_view(w_ptr);
            if (!orion_tv) return;
            AdwTabView* tab_view = orion_webview_tab_view_get_actual_view(orion_tv);
            if (!tab_view) return;

            GMenu* menu = g_menu_new();
            orion::gtk::fill_tab_context_menu(
                menu, w_ptr, tab_view, tab_page, reply,
                orion::gtk::CreateTabContextMenuType::sidebar,
                [popover_weak, rect, menu](orion::Error err) {
                    defer([menu]{ g_object_unref(menu); });
                    VERIFY_LOG(err);

                    auto popover_strong = popover_weak.lock();
                    if (!popover_strong) return;
                    GtkWidget* pop = GTK_WIDGET(popover_strong.get());
                    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &rect);
                    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
                    gtk_popover_menu_set_menu_model(GTK_POPOVER_MENU(pop), G_MENU_MODEL(menu));
                    gtk_popover_popup(GTK_POPOVER(pop));
                });
        });

    return TRUE;
}

static void
sync_tab_close_button_visibility(GtkWidget* close_btn)
{
    if (!close_btn) return;
    GtkWidget* row_box = gtk_widget_get_parent(close_btn);
    GtkWidget* anim_box = row_box ? gtk_widget_get_parent(row_box) : nullptr;
    GtkWidget* row_item = anim_box ? gtk_widget_get_parent(anim_box) : nullptr;
    if (!row_item) return;

    const GtkStateFlags flags = gtk_widget_get_state_flags(row_item);
    const bool is_hovered = (flags & GTK_STATE_FLAG_PRELIGHT) != 0;
    const bool is_selected = (flags & GTK_STATE_FLAG_SELECTED) != 0;

    GtkWidget* sidebar_widget = gtk_widget_get_ancestor(close_btn, APP_SIDEBAR_TYPE);
    const bool is_sidebar_layout =
        sidebar_widget && sidebar_get_sidebar_layout(APP_SIDEBAR(sidebar_widget));

    const gboolean show = is_hovered || (is_sidebar_layout && is_selected);
    if (gtk_widget_get_visible(close_btn) != show) {
        gtk_widget_set_visible(close_btn, show);
    }
}

static void
on_tab_row_state_flags_changed_for_close_btn(
    GtkWidget* /*row_item*/,
    GtkStateFlags /*previous_flags*/,
    gpointer user_data)
{
    sync_tab_close_button_visibility(GTK_WIDGET(user_data));
}

static void
on_tab_close_button_notify_root(GtkWidget* button, GParamSpec* /*pspec*/, gpointer /*user_data*/)
{
    if (!gtk_widget_get_root(button)) {
        return;
    }
    GtkWidget* row_box = gtk_widget_get_parent(button);
    GtkWidget* anim_box = row_box ? gtk_widget_get_parent(row_box) : nullptr;
    GtkWidget* row_item = anim_box ? gtk_widget_get_parent(anim_box) : nullptr;
    if (!row_item) {
        return;
    }

    g_signal_handlers_disconnect_by_func(
        row_item,
        reinterpret_cast<gpointer>(on_tab_row_state_flags_changed_for_close_btn),
        button);
    g_signal_connect_object(
        row_item,
        "state-flags-changed",
        G_CALLBACK(on_tab_row_state_flags_changed_for_close_btn),
        button,
        G_CONNECT_DEFAULT);
    sync_tab_close_button_visibility(button);
}

static void
sidebar_sync_all_tab_close_buttons(Sidebar* self)
{
    if (!self || !self->tabs_list_view) return;
    for (GtkWidget* row_holder = gtk_widget_get_first_child(GTK_WIDGET(self->tabs_list_view));
         row_holder != nullptr;
         row_holder = gtk_widget_get_next_sibling(row_holder))
    {
        GtkWidget* anim_box = gtk_widget_get_first_child(row_holder);
        GtkWidget* row_box = anim_box ? orion_tab_anim_box_unwrap(anim_box) : nullptr;
        if (!row_box) continue;
        for (GtkWidget* ch = gtk_widget_get_first_child(row_box);
             ch != nullptr;
             ch = gtk_widget_get_next_sibling(ch))
        {
            if (GTK_IS_BUTTON(ch) && gtk_widget_has_css_class(ch, "show-on-hover")) {
                sync_tab_close_button_visibility(ch);
                break;
            }
        }
    }
}

static void
on_sidebar_context_popover_show(GtkPopover* popover, gpointer /*user_data*/)
{
    orion::gtk::clamp_popover_to_window(popover, nullptr, 0, 8);
}

static void
on_sidebar_pinned_preview_show(GtkPopover* popover, gpointer /*user_data*/)
{
    orion::gtk::clamp_popover_to_window(popover, nullptr, 8, 10);
}

static void
on_menu_button_notify_popover(GtkMenuButton* menu_button, GParamSpec* /*pspec*/, gpointer /*user_data*/)
{
    if (GtkPopover* popover = gtk_menu_button_get_popover(menu_button)) {
        orion::gtk::install_popover_window_clamp(popover, 4, 10);
    }
}

static gboolean
on_sidebar_apply_narrow_class_idle(gpointer user_data)
{
    Sidebar* self = APP_SIDEBAR(user_data);
    self->cpp_wrapper.narrow_class_idle_id = 0;
    if (self->cpp_wrapper.is_narrow == self->cpp_wrapper.pending_narrow) {
        return G_SOURCE_REMOVE;
    }
    self->cpp_wrapper.is_narrow = self->cpp_wrapper.pending_narrow;
    if (self->cpp_wrapper.is_narrow) {
        gtk_widget_add_css_class(GTK_WIDGET(self), "orion-sidebar-narrow");
    } else {
        gtk_widget_remove_css_class(GTK_WIDGET(self), "orion-sidebar-narrow");
    }
    return G_SOURCE_REMOVE;
}

static void
sidebar_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    GTK_WIDGET_CLASS(sidebar_parent_class)->size_allocate(widget, width, height, baseline);
    Sidebar* self = APP_SIDEBAR(widget);
    const bool want_narrow = (width > 0 && width <= kSidebarNarrowThresholdPx);
    self->cpp_wrapper.pending_narrow = want_narrow;
    if (want_narrow != self->cpp_wrapper.is_narrow && self->cpp_wrapper.narrow_class_idle_id == 0) {
        self->cpp_wrapper.narrow_class_idle_id = g_idle_add(on_sidebar_apply_narrow_class_idle, self);
    }
}

static void
sidebar_init(Sidebar* self)
{
    std::construct_at(&self->cpp_wrapper);

    g_type_ensure(window_item_get_type());
    g_type_ensure(ORION_WEBVIEW_TAB_CONTENT_TYPE);
    g_type_ensure(ORION_TYPE_TAB_ANIM_BOX);
    g_type_ensure(ORION_TYPE_TABS_TRANSFORM_BIN);
    gtk_widget_init_template(GTK_WIDGET(self));

    // Vertical tab bar rubberband overscroll + 3-finger morphing indicator
    sidebar_tabs_list_view_attach_overscroll(self, self->tabs_scrolled_window, self->tabs_overscroll_bin);
    sidebar_current_window_tabs_view_setup_morph_indicator(self, self->tabs_morph_overlay, self->tab_morph_indicator);

    // Edge-to-edge Spaces strip hover tracking + magnetic snap scrolling
    if (self->workspace_strip_scrolled) {
        GtkEventController* strip_motion = gtk_event_controller_motion_new();
        g_signal_connect(strip_motion, "enter", G_CALLBACK(on_workspace_strip_enter), self);
        g_signal_connect(strip_motion, "leave", G_CALLBACK(on_workspace_strip_leave), self);
        gtk_widget_add_controller(GTK_WIDGET(self->workspace_strip_scrolled), strip_motion);

        GtkEventController* strip_scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
        gtk_event_controller_set_propagation_phase(strip_scroll, GTK_PHASE_CAPTURE);
        g_signal_connect(strip_scroll, "scroll-begin", G_CALLBACK(on_workspace_strip_scroll_begin), self);
        g_signal_connect(strip_scroll, "scroll", G_CALLBACK(on_workspace_strip_scroll), self);
        g_signal_connect(strip_scroll, "scroll-end", G_CALLBACK(on_workspace_strip_scroll_end), self);
        gtk_widget_add_controller(GTK_WIDGET(self->workspace_strip_scrolled), strip_scroll);
    }

    // 2-finger horizontal swipe across Workspaces over the vertical sidebar
    GtkEventController* ws_scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_HORIZONTAL);
    gtk_event_controller_set_propagation_phase(ws_scroll, GTK_PHASE_CAPTURE);
    g_signal_connect(ws_scroll, "scroll-begin", G_CALLBACK(on_workspace_swipe_scroll_begin), self);
    g_signal_connect(ws_scroll, "scroll", G_CALLBACK(on_workspace_swipe_scroll), self);
    g_signal_connect(ws_scroll, "scroll-end", G_CALLBACK(on_workspace_swipe_scroll_end), self);
    gtk_widget_add_controller(GTK_WIDGET(self->tabs_page), ws_scroll);

    // select the first row
    //gtk_list_box_select_row(self->windows_list_box, gtk_list_box_get_row_at_index(self->windows_list_box, 0));
    
    //gtk_column_view_set_header_factory(self->bookmarks_columnview, NULL);

    g_signal_connect(self->bookmarks_columnview, "realize", G_CALLBACK(sidebar_bookmarks_column_view_realize), self);
    g_signal_connect(self->bookmarks_columnview, "map", G_CALLBACK(sidebar_bookmarks_column_view_map), self);

    g_signal_connect(self->bookmarks_entry, "changed", G_CALLBACK(on_bookmarks_entry_changed), self);
    g_signal_connect(self->reading_list_entry, "changed", G_CALLBACK(on_reading_list_entry_changed), self);

    g_signal_connect(self->reading_list_list_view, "map", G_CALLBACK(on_reading_list_list_view_map), self);
    g_signal_connect(reading_list_toggle_group_get_unread_toggle_group(self->reading_list_toggle_group),
                    "notify::active",
                    G_CALLBACK(on_toggle_group_active_changed),
                    self);

    g_signal_connect(self->windows_list_view, "map", G_CALLBACK(on_tabs_window_selection_list_view_map), NULL);

    g_signal_connect(self, "realize", G_CALLBACK(sidebar_realize), NULL);
    g_signal_connect(self, "unrealize", G_CALLBACK(sidebar_unrealize), NULL);

    g_signal_connect(self->tabs_list_view, "map", G_CALLBACK(sidebar_tabs_list_view_map), NULL);

    // Escape in sidebar clears active search entry or returns focus to the displayed WebView.
    GtkEventController* sidebar_key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(sidebar_key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(sidebar_key_ctrl, "key-pressed", G_CALLBACK(on_sidebar_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), sidebar_key_ctrl);

    // Shift+F10 / Menu key opens the context menu for the focused sidebar tab.
    if (self->tabs_list_view) {
        GtkEventController* tabs_key_ctrl = gtk_event_controller_key_new();
        g_signal_connect(tabs_key_ctrl, "key-pressed", G_CALLBACK(on_sidebar_tab_list_key_pressed), self);
        gtk_widget_add_controller(GTK_WIDGET(self->tabs_list_view), tabs_key_ctrl);
    }
    if (self->pinned_tabs_grid_view) {
        GtkEventController* pinned_key_ctrl = gtk_event_controller_key_new();
        g_signal_connect(pinned_key_ctrl, "key-pressed", G_CALLBACK(on_sidebar_tab_list_key_pressed), self);
        gtk_widget_add_controller(GTK_WIDGET(self->pinned_tabs_grid_view), pinned_key_ctrl);
    }

    setup_context_menus(self);

    if (self->sidebar_menu_button) {
        on_menu_button_notify_popover(self->sidebar_menu_button, nullptr, nullptr);
        g_signal_connect(self->sidebar_menu_button, "notify::popover", G_CALLBACK(on_menu_button_notify_popover), nullptr);
    }
    if (self->current_window_menu_button) {
        on_menu_button_notify_popover(self->current_window_menu_button, nullptr, nullptr);
        g_signal_connect(self->current_window_menu_button, "notify::popover", G_CALLBACK(on_menu_button_notify_popover), nullptr);
    }
    if (self->tabs_list_view_popover_menu) {
        orion::gtk::install_popover_window_clamp(GTK_POPOVER(self->tabs_list_view_popover_menu), 0, 8);
    }
    if (self->new_tab_button_popover_menu) {
        orion::gtk::install_popover_window_clamp(GTK_POPOVER(self->new_tab_button_popover_menu), 0, 8);
    }
}

static float
bool_to_float(GtkListItem* item, gboolean val)
{
    return val ? 1.0 : 0.0;
}

static int
indent_to_margin(GtkListItem* item, int indent)
{
    return 16*indent;
}

//debug functions
/*
static char*
bool_to_string(GtkListItem* item, gboolean val)
{
    return g_strdup_printf("%i", val);
}
*/
static char*
double_to_string(GtkListItem* item, double val)
{
    return g_strdup_printf("%f", val);
}
static char*
int64_to_string(GtkListItem* item, int64_t val)
{
    return g_strdup_printf("%" PRId64, val);
}
static gboolean
invert_bool(GtkListItem* item, gboolean val)
{
    return !val;
}

static char*
get_uri_authority(GtkListItem* item, const char* uri)
{
    return g_strdup(orion::Uri::parse_strict(uri).authority().c_str());
}

static gboolean
is_audio_indicator_visible(GtkListItem* item, gboolean is_playing_audio, gboolean is_muted)
{
    return is_playing_audio || is_muted;
}

static gchar*
audio_indicator_icon_name(GtkListItem* item, gboolean is_muted)
{
    return g_strdup(is_muted ? "speaker-0-symbolic" : "speaker-3-symbolic");
}

static gchar*
audio_indicator_tooltip(GtkListItem* item, gboolean is_muted)
{
    return g_strdup(is_muted ? _("Unmute Tab") : _("Mute Tab"));
}

static char*
id_to_string(GtkListItem* item, int64_t id)
{
    return g_strdup_printf("%ld", id);
}

static char*
seq_num_to_string(GtkListItem* item, double val)
{
    return g_strdup_printf("%lf", val);
}

static void
sidebar_root(GtkWidget* self)
{
    GTK_WIDGET_CLASS(sidebar_parent_class)->root(self); // always call up

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) {
        orion::log_debug("sidebar: could not find root main window");
        return;
    }

    GAction* toolbar_item_style_action = g_action_map_lookup_action(G_ACTION_MAP(win), "toolbar-item-style");
    g_signal_connect(toolbar_item_style_action, "notify::state", G_CALLBACK(update_toolbar_item_label_visibility_cb), self);
}

static void
sidebar_class_init(SidebarClass* klass)
{
    G_OBJECT_CLASS(klass)->dispose = sidebar_dispose;
    G_OBJECT_CLASS(klass)->finalize = sidebar_finalize;
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->root = sidebar_root;
    widget_class->size_allocate = sidebar_size_allocate;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/main_window/sidebar/sidebar.ui");
    gtk_widget_class_bind_template_callback(widget_class, on_sidebar_button_clicked);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_label);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, windows_page);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_page);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, bookmarks_page);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, reading_list_page);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, bookmarks_columnview);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_list_view);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, pinned_tabs_grid_view);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, reading_list_list_view);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, new_tab_button);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, page_stack);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, reading_list_toggle_group);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, windows_list_view);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_list_view_popover_menu);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, bookmarks_entry);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, reading_list_entry);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, new_tab_button_popover_menu);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, current_window_menu_button);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_button);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_menu_button);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_label);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_top_box);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_top_separator);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tab_groups_row);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tab_groups_separator);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_label_row);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_layout_header);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_header_new_tab_button);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, nav_host);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, address_host);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, favorites_grid);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, pinned_section_label);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, today_divider);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_inline_new_tab_button);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, sidebar_layout_footer);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, space_dots_box);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, workspace_strip_scrolled);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, workspace_strip_nudge_bin);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, workspace_strip_box);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_nudge_bin);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_morph_overlay);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tab_morph_indicator);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_scrolled_window);
    gtk_widget_class_bind_template_child(widget_class, Sidebar, tabs_overscroll_bin);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_title_notify_root);

    gtk_widget_class_bind_template_callback(widget_class, on_sidebar_bookmarks_column_view_activate);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_row_secondary_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_row_secondary_released);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_secondary_released);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_row_middle_released);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_expander_notify_expanded);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_expander_notify_root);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_favicon_notify_root);
    gtk_widget_class_bind_template_callback(widget_class, get_tab_expander_expanded);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_title_notify_root);
    gtk_widget_class_bind_template_callback(widget_class, get_tab_icon_visible);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_menu_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_close_page_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_close_button_notify_root);
    gtk_widget_class_bind_template_callback(widget_class, on_sidebar_context_popover_show);
    gtk_widget_class_bind_template_callback(widget_class, on_sidebar_pinned_preview_show);
    gtk_widget_class_bind_template_callback(widget_class, is_audio_indicator_visible);
    gtk_widget_class_bind_template_callback(widget_class, audio_indicator_icon_name);
    gtk_widget_class_bind_template_callback(widget_class, audio_indicator_tooltip);
    gtk_widget_class_bind_template_callback(widget_class, on_sidebar_tab_audio_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drag_source_prepare);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drag_source_drag_begin);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drag_source_drag_end);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drop_target_drop);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drag_source_prepare);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drag_source_drag_begin);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drag_source_drag_end);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drop_target_drop);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drop_target_motion);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_drop_target_drop);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_drop_target_motion);
    gtk_widget_class_bind_template_callback(widget_class, on_tabs_list_view_drop_target_leave);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drop_target_leave);
    gtk_widget_class_bind_template_callback(widget_class, load_image_from_reading_list_item);
    gtk_widget_class_bind_template_callback(widget_class, get_reading_list_title_from_item);
    gtk_widget_class_bind_template_callback(widget_class, get_reading_list_address_from_item);
    gtk_widget_class_bind_template_callback(widget_class, get_reading_list_description_from_item);
    gtk_widget_class_bind_template_callback(widget_class, on_reading_list_list_view_map);
    gtk_widget_class_bind_template_callback(widget_class, on_reading_list_list_view_row_secondary_released);
    gtk_widget_class_bind_template_callback(widget_class, on_reading_list_list_view_secondary_released);
    gtk_widget_class_bind_template_callback(widget_class, on_new_window_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_new_tab_button_secondary_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_new_tab_button_secondary_released);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tabs_list_view_item_secondary_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_event_controller_motion_enter);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_state_flags_changed);
    gtk_widget_class_bind_template_callback(widget_class, bool_to_float);
    gtk_widget_class_bind_template_callback(widget_class, indent_to_margin);
    //gtk_widget_class_bind_template_callback(widget_class, bool_to_string);
    gtk_widget_class_bind_template_callback(widget_class, double_to_string);
    gtk_widget_class_bind_template_callback(widget_class, int64_to_string);
    gtk_widget_class_bind_template_callback(widget_class, invert_bool);
    gtk_widget_class_bind_template_callback(widget_class, get_uri_authority);
    gtk_widget_class_bind_template_callback(widget_class, window_item_factory_setup);
    gtk_widget_class_bind_template_callback(widget_class, window_item_factory_bind);
    gtk_widget_class_bind_template_callback(widget_class, bind_object_with_label_to_window);
    gtk_widget_class_bind_template_callback(widget_class, id_to_string);
    gtk_widget_class_bind_template_callback(widget_class, seq_num_to_string);
}
