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

    // Workspace strip state
    std::vector<orion::WindowId> workspace_ids;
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

    // Pinned tabs: titled rows in the sidebar layout, a 6-column icon grid otherwise. Change the bound
    // that does not conflict first (min must not exceed max).
    if (enabled) {
        gtk_grid_view_set_min_columns(self->pinned_tabs_grid_view, 1);
        gtk_grid_view_set_max_columns(self->pinned_tabs_grid_view, 1);
    } else {
        gtk_grid_view_set_max_columns(self->pinned_tabs_grid_view, 6);
        gtk_grid_view_set_min_columns(self->pinned_tabs_grid_view, 6);
    }

    if (enabled) {
        sidebar_layout_sections_attach(self);
    } else {
        sidebar_layout_sections_detach(self);
    }
    sidebar_layout_sections_rebuild_pinned_rows(self);
    // Today leaves out tabs shown by favourite tiles, in this layout only
    sidebar_tabs_list_view_refilter(self);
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
        consider(static_cast<double>(rect.origin.x + rect.size.width) + kRightPad - page);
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
    double desired = cur;
    if (static_cast<double>(rect.origin.x) - kLeftPad < cur) {
        desired = static_cast<double>(rect.origin.x) - kLeftPad;
    } else if (static_cast<double>(rect.origin.x + rect.size.width) + kRightPad > cur + page) {
        desired = static_cast<double>(rect.origin.x + rect.size.width) + kRightPad - page;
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

    const orion::WindowId current_id = main_window_get_window_id(win);

    self->cpp_wrapper.workspace_ids.clear();
    self->cpp_wrapper.workspace_ids.reserve(windows.size());

    while (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->workspace_strip_box))) {
        gtk_box_remove(self->workspace_strip_box, ch);
    }

    // Keep the sidebar header clean when only the default unnamed "Main" space exists.
    // Once the user creates a second space or gives this space a custom name, show the pills.
    const bool show_space_pills =
        windows.size() > 1 || (windows.size() == 1 && !windows[0].name.empty());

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
        gtk_widget_set_focusable(pill, FALSE);
        gtk_widget_set_tooltip_text(pill, label_text.c_str());
        g_object_set_data(
            G_OBJECT(pill),
            "orion-workspace-window-id",
            GSIZE_TO_POINTER(static_cast<gsize>(w.id.value)));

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

        gtk_button_set_child(GTK_BUTTON(pill), inner);
        g_signal_connect(pill, "clicked", G_CALLBACK(on_workspace_pill_clicked), nullptr);
        gtk_box_append(self->workspace_strip_box, pill);
    }

    GtkWidget* add_btn = gtk_button_new_from_icon_name("ph-plus-symbolic");
    gtk_widget_add_css_class(add_btn, "orion-workspace-add-btn");
    gtk_widget_set_valign(add_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focusable(add_btn, FALSE);
    gtk_widget_set_tooltip_text(add_btn, _("New Space"));
    gtk_actionable_set_action_name(GTK_ACTIONABLE(add_btn), "win.new-saved-window");
    gtk_box_append(self->workspace_strip_box, add_btn);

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

    const orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    const uint64_t gen = ++self->cpp_wrapper.workspace_reload_generation;
    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_window_ids({.profile_id = profile_id},
        [self_weak, gen](orion::GetWindowIdsReply reply) {
            VERIFY_LOG(reply.err);
            if (reply.err) return;
            global_core_api->get_windows(reply.ids,
                [self_weak, gen](orion::GetWindowsReply w_reply) {
                    VERIFY_LOG(w_reply.err);
                    if (w_reply.err) return;
                    auto self_strong = self_weak.lock();
                    if (!self_strong) return;
                    Sidebar* sb = APP_SIDEBAR(self_strong.get());
                    if (sb->cpp_wrapper.workspace_reload_generation != gen) return;
                    workspace_strip_populate(sb, w_reply.windows);
                });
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
                !change.created.empty()
                || !change.deleted.empty()
                || change.updated_name
                || change.updated_icon_name
                || change.updated_seq_num
                || change.updated_is_tab_group
                || change.updated_is_private;
            if (!list_relevant) return;

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            sidebar_refresh_workspaces(APP_SIDEBAR(self_strong.get()));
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


    setup_context_menus(self);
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
