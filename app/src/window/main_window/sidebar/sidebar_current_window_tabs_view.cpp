#define ENABLE_VERBOSE_LOGS 0

#include "sidebar_current_window_tabs_view.h"
#include "window/main_window/main_window.h"
#include "window/main_window/tab_anim_box.h"
#include "data_item/window_item.h"
#include "window/window_list_box.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/main_window/sidebar/sidebar.h"
#include "util/click_util.h"
#include "util/image_util.h"
#include "util/tab_context_menu.h"
#include "util/menu_util.h"
#include "util/action_util.h"
#include "util/text_util.h"
#include "util/custom_uri_util.h"
#include "window/columnview/orion_tab_selection_model.h"
#include "window/main_window/sidebar/sidebar_layout_sections.h"
#include "window/columnview/orion_filter_selection_model.h"
#include "cirruskit/cirrus_spring.h"

#include <common/src/defer.h>
#include <core/settings.h>
#include <algorithm>
#include <cmath>
#include <string>

namespace {

std::string
format_sidebar_tab_tooltip(AdwTabPage* page, OrionWebviewTabContent* content)
{
    const char* title = page ? adw_tab_page_get_title(page) : nullptr;
    std::string base = (title && title[0] != '\0') ? std::string(title) : std::string();
    if (base.empty() && content) {
        base = orion_webview_tab_content_get_title(content);
    }
    const bool is_sleeping = content && (orion_webview_tab_content_get_is_suspended(content) != FALSE);
    if (is_sleeping) {
        if (base.empty()) {
            return std::string(_("New Tab")) + " · " + _("Sleeping");
        }
        return base + " · " + _("Sleeping");
    }
    return base;
}

struct SidebarTabSleepingWatcher {
    GWeakRef row_weak;
    GWeakRef page_weak;
    GWeakRef content_weak;
    gulong suspended_handler_id = 0;
    gulong title_handler_id = 0;
    gulong icon_handler_id = 0;

    SidebarTabSleepingWatcher()
    {
        g_weak_ref_init(&row_weak, nullptr);
        g_weak_ref_init(&page_weak, nullptr);
        g_weak_ref_init(&content_weak, nullptr);
    }

    ~SidebarTabSleepingWatcher()
    {
        unbind();
        g_weak_ref_clear(&row_weak);
        g_weak_ref_clear(&page_weak);
        g_weak_ref_clear(&content_weak);
    }

    void unbind()
    {
        if (GObject* content_obj = G_OBJECT(g_weak_ref_get(&content_weak))) {
            if (suspended_handler_id != 0) {
                g_signal_handler_disconnect(content_obj, suspended_handler_id);
            }
            g_object_unref(content_obj);
        }
        suspended_handler_id = 0;
        g_weak_ref_set(&content_weak, nullptr);

        if (GObject* page_obj = G_OBJECT(g_weak_ref_get(&page_weak))) {
            if (title_handler_id != 0) {
                g_signal_handler_disconnect(page_obj, title_handler_id);
            }
            if (icon_handler_id != 0) {
                g_signal_handler_disconnect(page_obj, icon_handler_id);
            }
            g_object_unref(page_obj);
        }
        title_handler_id = 0;
        icon_handler_id = 0;
        g_weak_ref_set(&page_weak, nullptr);

        if (GtkWidget* row = GTK_WIDGET(g_weak_ref_get(&row_weak))) {
            gtk_widget_remove_css_class(row, "cirrus-tab-sleeping");
            gtk_widget_set_tooltip_text(row, nullptr);
            g_object_unref(row);
        }
    }

    void sync()
    {
        GtkWidget* row = GTK_WIDGET(g_weak_ref_get(&row_weak));
        if (!row) return;
        defer([row]{ g_object_unref(row); });

        AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&page_weak));
        defer([page]{ if (page) g_object_unref(page); });

        OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(g_weak_ref_get(&content_weak));
        if (!content && page) {
            GtkWidget* page_child = adw_tab_page_get_child(page);
            if (page_child && ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) {
                if (OrionWebviewTabContent* late_content =
                        orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(page_child))) {
                    g_weak_ref_set(&content_weak, late_content);
                    suspended_handler_id = g_signal_connect(
                        late_content, "notify::is-suspended", G_CALLBACK(on_page_or_content_notify), this);
                    content = ORION_WEBVIEW_TAB_CONTENT(g_object_ref(late_content));
                }
            }
        }
        defer([content]{ if (content) g_object_unref(content); });

        const bool is_sleeping = content && (orion_webview_tab_content_get_is_suspended(content) != FALSE);
        if (is_sleeping) {
            gtk_widget_add_css_class(row, "cirrus-tab-sleeping");
        } else {
            gtk_widget_remove_css_class(row, "cirrus-tab-sleeping");
        }

        GtkWidget* sidebar_widget = gtk_widget_get_ancestor(row, APP_SIDEBAR_TYPE);
        const bool use_native_tooltip = sidebar_widget && sidebar_get_sidebar_layout(APP_SIDEBAR(sidebar_widget));
        if (use_native_tooltip || is_sleeping) {
            std::string tooltip = format_sidebar_tab_tooltip(page, content);
            gtk_widget_set_tooltip_text(row, tooltip.empty() ? nullptr : tooltip.c_str());
        } else {
            gtk_widget_set_tooltip_text(row, nullptr);
        }
    }

    void bind(GtkListItem* item)
    {
        unbind();
        if (!item) return;

        GtkWidget* row = orion_tab_anim_box_unwrap(gtk_list_item_get_child(item));
        g_weak_ref_set(&row_weak, row);

        AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
        if (!page) return;

        g_weak_ref_set(&page_weak, page);
        title_handler_id = g_signal_connect(page, "notify::title", G_CALLBACK(on_page_or_content_notify), this);
        icon_handler_id = g_signal_connect(page, "notify::icon", G_CALLBACK(on_page_or_content_notify), this);

        GtkWidget* page_child = adw_tab_page_get_child(page);
        if (page_child && ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) {
            if (OrionWebviewTabContent* content =
                    orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(page_child))) {
                g_weak_ref_set(&content_weak, content);
                suspended_handler_id = g_signal_connect(
                    content, "notify::is-suspended", G_CALLBACK(on_page_or_content_notify), this);
            }
        }

        sync();
    }

    static void on_page_or_content_notify(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer user_data)
    {
        auto* self = static_cast<SidebarTabSleepingWatcher*>(user_data);
        self->sync();
    }

    static void on_list_item_notify_item(GObject* obj, GParamSpec* /*pspec*/, gpointer user_data)
    {
        auto* self = static_cast<SidebarTabSleepingWatcher*>(user_data);
        self->bind(GTK_LIST_ITEM(obj));
    }
};

constexpr const char* k_sidebar_sleeping_watcher_key = "cirrus-sidebar-sleeping-watcher";

void
ensure_sidebar_tab_sleeping_watcher(GtkListItem* item, bool rebind_if_exists)
{
    if (!item) return;
    auto* watcher = static_cast<SidebarTabSleepingWatcher*>(
        g_object_get_data(G_OBJECT(item), k_sidebar_sleeping_watcher_key));
    if (!watcher) {
        watcher = new SidebarTabSleepingWatcher();
        g_signal_connect(
            item, "notify::item", G_CALLBACK(SidebarTabSleepingWatcher::on_list_item_notify_item), watcher);
        g_object_set_data_full(
            G_OBJECT(item),
            k_sidebar_sleeping_watcher_key,
            watcher,
            [](gpointer data) { delete static_cast<SidebarTabSleepingWatcher*>(data); });
        watcher->bind(item);
    } else if (rebind_if_exists) {
        watcher->bind(item);
    }
}

} // namespace

static gboolean
is_page_pinned_filter_func(gpointer item, gpointer user_data)
{
    bool is_pinned = GPOINTER_TO_INT(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(item);
    return adw_tab_page_get_pinned(page) == is_pinned;
}

// Caller of this function takes ownership of the returned selection model and is responsible for freeing it
static OrionFilterSelectionModel*
create_pinned_selection(Sidebar* sidebar, OrionWebviewTabView* orion_webview_tab_view)
{
    AdwTabView* tab_view = orion_webview_tab_view_get_actual_view(orion_webview_tab_view);
    GtkSelectionModel* all_pages_model = adw_tab_view_get_pages(tab_view);

    GtkCustomFilter* pinned_filter = gtk_custom_filter_new(is_page_pinned_filter_func, GINT_TO_POINTER(TRUE), NULL);
    defer([pinned_filter]{ g_object_unref(pinned_filter); });
    OrionFilterSelectionModel* pinned_selection = orion_filter_selection_model_new(all_pages_model);
    orion_filter_selection_model_set_filter(pinned_selection, GTK_FILTER(pinned_filter));


    return pinned_selection;
}

// Unpinned tabs list: show all unpinned tabs (no favorites tile grid hiding open tabs)
static gboolean
is_page_listed_filter_func(gpointer item, gpointer user_data)
{
    AdwTabPage* page = ADW_TAB_PAGE(item);
    return !adw_tab_page_get_pinned(page);
}

static constexpr const char* k_tabs_list_filter_key = "orion-tabs-list-filter";

// Caller of this function takes ownership of the returned selection model and is responsible for freeing it
static OrionFilterSelectionModel*
create_unpinned_selection(Sidebar* sidebar, OrionWebviewTabView* orion_webview_tab_view)
{
    AdwTabView* tab_view = orion_webview_tab_view_get_actual_view(orion_webview_tab_view);
    GtkSelectionModel* all_pages_model = adw_tab_view_get_pages(tab_view);

    GtkCustomFilter* unpinned_filter = gtk_custom_filter_new(is_page_listed_filter_func, sidebar, NULL);
    defer([unpinned_filter]{ g_object_unref(unpinned_filter); });
    g_object_set_data_full(G_OBJECT(sidebar), k_tabs_list_filter_key, g_object_ref(unpinned_filter), g_object_unref);
    OrionFilterSelectionModel* unpinned_selection = orion_filter_selection_model_new(all_pages_model);
    orion_filter_selection_model_set_filter(unpinned_selection, GTK_FILTER(unpinned_filter));

    return unpinned_selection;
}

void
sidebar_tabs_list_view_refilter(Sidebar* self)
{
    GtkFilter* filter = GTK_FILTER(g_object_get_data(G_OBJECT(self), k_tabs_list_filter_key));
    if (filter) {
        gtk_filter_changed(filter, GTK_FILTER_CHANGE_DIFFERENT);
    }
}

void
sidebar_tabs_list_view_setup_tabs_lists(Sidebar* self, OrionWebviewTabView* orion_webview_tab_view)
{   
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));

    {
        GtkGridView* pinned_grid_view = sidebar_get_pinned_tabs_grid_view(self);
        OrionFilterSelectionModel* pinned_selection = create_pinned_selection(self, orion_webview_tab_view);
        defer([pinned_selection]{ g_object_unref(pinned_selection); });
        gtk_grid_view_set_model(pinned_grid_view, GTK_SELECTION_MODEL(pinned_selection));
    }
    {
        GtkListView* unpinned_list_view = sidebar_get_unpinned_tabs_list_view(self);
        OrionFilterSelectionModel* unpinned_selection = create_unpinned_selection(self, orion_webview_tab_view);
        defer([unpinned_selection]{ g_object_unref(unpinned_selection); });
        
        OrionTabSelectionModel* model = orion_tab_selection_model_new(G_LIST_MODEL(unpinned_selection));
        defer([model]{ g_object_unref(model); });
        
        GAction* show_nested_setting = g_action_map_lookup_action(G_ACTION_MAP(win), "show-nested-tabs");
        GVariant* state = g_action_get_state(show_nested_setting);
        defer([state]{ g_variant_unref(state); });
        g_object_set(model, "show-nested-tabs", g_variant_get_boolean(state), NULL);
        g_object_bind_property_full(show_nested_setting, "state", model, "show-nested-tabs", G_BINDING_DEFAULT, orion::gtk::action_state_to_bool_transform, NULL, NULL, NULL);

        sidebar_set_unpinned_tabs_selection(self, GTK_SELECTION_MODEL(unpinned_selection));
        gtk_list_view_set_model(unpinned_list_view, GTK_SELECTION_MODEL(model));

    }
}

void
sidebar_tabs_list_view_map(GtkListView* view, gpointer user_data)
{
    orion::log_verbose("sidebar: sidebar_tabs_list_view_map");

    Sidebar* sidebar = APP_SIDEBAR(gtk_widget_get_ancestor(GTK_WIDGET(view), APP_SIDEBAR_TYPE));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));

    orion::gtk::WeakRefWrapper sidebar_weak(sidebar);
    orion::WindowId current_window_id = main_window_get_window_id(win);

    create_window_context_menu_async(current_window_id, win, [sidebar_weak](GMenu* menu){
        auto sidebar_strong = sidebar_weak.lock();
        if (!sidebar_strong) return;
        Sidebar* sidebar = APP_SIDEBAR(sidebar_strong.get());

        GtkMenuButton* current_window_menu_button = sidebar_get_current_window_menu_button(sidebar);
        gtk_menu_button_set_menu_model(current_window_menu_button, G_MENU_MODEL(menu));
    });
}

static void
blank_space_secondary_released_cb(GtkGestureClick* click, gdouble x, gdouble y, Sidebar* sidebar, GtkPopoverMenu* popover_menu)
{
    orion::log_verbose("sidebar: blank_space_secondary_released_cb");
    
    GdkRectangle rect = {.x = (int)x, .y = (int)y, .width = 1, .height = 1};
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(sidebar)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper popover_menu_weak(popover_menu);

    orion::GetRecentlyClosedTabIdsQuery query{
        .profile_id = profile_id,
        .window_id = std::nullopt, // do not filter by window
    };

    global_core_api->get_recently_closed_tab_ids(query, [rect,popover_menu_weak](orion::GetRecentlyClosedTabIdsReply reply){
        VERIFY_LOG(reply.err);
        global_core_api->get_recently_closed_tabs(reply.ids, [rect,popover_menu_weak](orion::GetRecentlyClosedTabsReply reply){
            VERIFY_LOG(reply.err);

            auto popover_menu_strong = popover_menu_weak.lock();
            if (!popover_menu_strong) return;
            GtkPopoverMenu* popover_menu = GTK_POPOVER_MENU(popover_menu_strong.get());

            GMenu* root = g_menu_new();
            defer([root]{ g_object_unref(root); });
            {
                GMenu* section = g_menu_new();
                defer([section]{ g_object_unref(section); });
                GMenuItem* item = g_menu_item_new(_("New Tab"), "win.new-tab");
                defer([item]{ g_object_unref(item); });
                g_menu_append_item(section, item);
                g_menu_append_section(root, NULL, G_MENU_MODEL(section));
            }
            {
                GMenu* section = g_menu_new();
                defer([section]{ g_object_unref(section); });
                GMenuItem* item = g_menu_item_new(_("Show Nested Tabs"), "win.show-nested-tabs");
                defer([item]{ g_object_unref(item); });
                g_menu_append_item(section, item);
                g_menu_append_section(root, NULL, G_MENU_MODEL(section));
            }
            {
                GMenu* section = g_menu_new();
                defer([section]{ g_object_unref(section); });
                for (const auto& tab : reply.tabs) {
                    std::string title = tab.name;
                    if (orion::Uri::parse_strict(tab.uri.c_str()).known_scheme() == orion::Uri::Scheme::orion) {
                        title = orion::custom_uri_get_corresponding_title(tab.uri);
                    } else if (tab.name.empty()) {
                        title = _("<no-title>");
                    }
                    orion::gtk::menu_append_action_with_int64_target(
                        section, orion::text::ellipsize_string(title, MAX_CONTEXT_MENU_USER_STRING_LENGTH).c_str(), "win.open-recently-closed-tab", tab.id.value
                    );
                }
                g_menu_append_section(root, _("Recently Closed Tabs"), G_MENU_MODEL(section));
            }
            gtk_popover_set_pointing_to(GTK_POPOVER(popover_menu), &rect);
            gtk_popover_set_has_arrow(GTK_POPOVER(popover_menu), FALSE);
            gtk_popover_menu_set_menu_model(popover_menu, G_MENU_MODEL(root));
            gtk_popover_popup(GTK_POPOVER(popover_menu));
        });
    });
}

void
on_tabs_list_view_secondary_released(Sidebar* sidebar, gint n_press, gdouble x, gdouble y, GtkGestureClick* click)
{
    orion::log_verbose("on_tabs_list_view_secondary_released: click=%p user_data=%p x=%f y=%f", click, sidebar, x, y);
    GtkPopoverMenu* popover_menu = sidebar_get_tabs_list_view_popover_menu(sidebar);
    blank_space_secondary_released_cb(click, x, y, sidebar, popover_menu);
}

static void
close_tab_page_of_list_item(MainWindow* win, GtkListItem* list_item)
{
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(list_item));
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    adw_tab_view_close_page(orion_webview_tab_view_get_actual_view(view), page);
}

void
on_close_page_button_clicked(GtkButton* self, gpointer user_data)
{
    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    close_tab_page_of_list_item(main_window, GTK_LIST_ITEM(user_data));
}

void
on_sidebar_tab_audio_button_clicked(GtkButton* self, gpointer user_data)
{
    GtkListItem* item = GTK_LIST_ITEM(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    orion_webview_tab_container_set_is_muted(container, !orion_webview_tab_container_get_is_muted(container));
}

static void
clear_tab_dnd_highlights(GtkWidget* widget)
{
    if (!widget) return;
    gtk_widget_remove_css_class(widget, "dnd-highlight-top");
    gtk_widget_remove_css_class(widget, "dnd-highlight-bottom");
    gtk_widget_remove_css_class(widget, "dnd-highlight-left-static");
    gtk_widget_remove_css_class(widget, "dnd-highlight-right-static");
    gtk_widget_remove_css_class(widget, "dnd-highlight-whole");
}

static bool
get_window_show_nested_tabs(GtkWidget* widget)
{
    if (!widget) return false;
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!root || !G_IS_ACTION_MAP(root)) return false;
    GAction* action = g_action_map_lookup_action(G_ACTION_MAP(root), "show-nested-tabs");
    if (!action) return false;
    GVariant* state = g_action_get_state(action);
    if (!state) return false;
    defer([state]{ g_variant_unref(state); });
    return g_variant_get_boolean(state);
}

static constexpr gint64 kLiveReorderCooldownUs = 55'000; // 55 ms hysteresis cooldown

static void
mark_drag_live_reordered(GdkDrag* drag, bool value)
{
    if (!drag) return;
    g_object_set_data(G_OBJECT(drag), "orion-drag-live-reordered", GINT_TO_POINTER(value ? 1 : 0));
}

static bool
is_drag_live_reordered(GdkDrag* drag)
{
    if (!drag) return false;
    return g_object_get_data(G_OBJECT(drag), "orion-drag-live-reordered") != nullptr;
}

static void
persist_live_reorder_if_needed(GdkDrag* drag, OrionWebviewTabView* view, AdwTabPage* page)
{
    if (!drag || !view || !page) return;
    if (!is_drag_live_reordered(drag)) return;
    mark_drag_live_reordered(drag, false);
    orion_webview_tab_view_persist_page_order(view, page);
}

static AdwTabView*
get_drag_source_tab_view(GdkDrag* drag)
{
    if (!drag) return nullptr;
    GWeakRef* weak_ref = static_cast<GWeakRef*>(
        g_object_get_data(G_OBJECT(drag), "orion-sidebar-tab-page-dnd-source"));
    if (!weak_ref) {
        weak_ref = static_cast<GWeakRef*>(
            g_object_get_data(G_OBJECT(drag), "orion-sidebar-pinned-tab-page-dnd-source"));
    }
    if (!weak_ref) return nullptr;
    return ADW_TAB_VIEW(g_weak_ref_get(weak_ref));
}

static bool
try_live_reorder_tab(GdkDrag* drag, MainWindow* win, AdwTabView* this_view, AdwTabPage* dragged_page, int desired)
{
    if (!drag || !win || !this_view || !dragged_page) return false;
    const int src_pos = adw_tab_view_get_page_position(this_view, dragged_page);
    if (src_pos < 0 || desired == src_pos) return false;

    const gint64 now_us = g_get_monotonic_time();
    const gint64 last_swap_us = static_cast<gint64>(
        GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(drag), "orion-drag-last-swap-us")));
    if (last_swap_us > 0 && (now_us - last_swap_us) < kLiveReorderCooldownUs) {
        return false;
    }

    orion_tab_anim_snapshot_positions(GTK_WIDGET(win));
    adw_tab_view_reorder_page(this_view, dragged_page, desired);
    g_object_set_data(G_OBJECT(drag), "orion-drag-last-swap-us", GSIZE_TO_POINTER(static_cast<gsize>(now_us)));
    mark_drag_live_reordered(drag, true);
    return true;
}

GdkContentProvider*
on_pinned_tab_drag_source_prepare(GtkDragSource* self, gdouble x, gdouble y, gpointer user_data)
{
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(GTK_LIST_ITEM(user_data)));
    if (!page) return NULL;
    GdkContentProvider* prov = gdk_content_provider_new_typed(ADW_TYPE_TAB_PAGE, page);
    return prov;
}

void
on_pinned_tab_drag_source_drag_begin(GtkDragSource* self, GdkDrag* drag, gpointer user_data)
{
    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(widget)));
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);

    if (widget) {
        GdkPaintable* paintable = gtk_widget_paintable_new(widget);
        if (paintable) {
            gtk_drag_source_set_icon(self, paintable, 16, 16);
            g_object_unref(paintable);
        }
        gtk_widget_add_css_class(widget, "orion-tab-dragging");
    }

    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(GTK_LIST_ITEM(user_data)));
    if (page) {
        g_object_set_data_full(G_OBJECT(drag), "orion-dragged-tab-page", g_object_ref(page), g_object_unref);
        orion_tab_anim_set_dragged_page(page);
    }

    GWeakRef* weak_ref = g_new(GWeakRef, 1);
    g_weak_ref_init(weak_ref, orion_webview_tab_view_get_actual_view(view));
    
    g_object_set_data_full(G_OBJECT(drag), "orion-sidebar-pinned-tab-page-dnd-source", weak_ref,
        [](gpointer data) {
            GWeakRef* wr = static_cast<GWeakRef*>(data);
            g_weak_ref_clear(wr);
            g_free(wr);
        });
}

void
on_pinned_tab_drag_source_drag_end(GtkDragSource* self, GdkDrag* drag, gpointer user_data)
{
    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    if (widget) {
        gtk_widget_remove_css_class(widget, "orion-tab-dragging");
    }
    orion_tab_anim_set_dragged_page(nullptr);

    if (widget && drag) {
        GtkRoot* root = gtk_widget_get_root(widget);
        AdwTabPage* page = ADW_TAB_PAGE(g_object_get_data(G_OBJECT(drag), "orion-dragged-tab-page"));
        if (root && MAIN_IS_WINDOW(root) && page) {
            persist_live_reorder_if_needed(drag, main_window_get_webview_tab_view(MAIN_WINDOW(root)), page);
        }
    }
}

gboolean
on_pinned_tab_drop_target_drop(GtkDropTarget* self, const GValue* val, gdouble x, gdouble y, gpointer user_data)
{
    GtkWidget* row_widget = orion_tab_anim_box_unwrap(gtk_list_item_get_child(GTK_LIST_ITEM(user_data)));
    clear_tab_dnd_highlights(row_widget);

    //relies on existing in the same address space as all other windows
    GdkDrag* drag = gdk_drop_get_drag(gtk_drop_target_get_current_drop(self));
    if (!drag) return FALSE;
    GWeakRef* weak_ref = (GWeakRef*)g_object_get_data(G_OBJECT(drag), "orion-sidebar-pinned-tab-page-dnd-source");
    if (!weak_ref) return FALSE;

    AdwTabView* original_view = ADW_TAB_VIEW(g_weak_ref_get(weak_ref));
    if(original_view)
    {
        defer([original_view]{ g_object_unref(original_view); });
        AdwTabPage* target_page = ADW_TAB_PAGE(gtk_list_item_get_item(GTK_LIST_ITEM(user_data)));
        AdwTabPage* dropped_page = ADW_TAB_PAGE(g_value_get_object(val));
        if (!target_page || !dropped_page) return TRUE;

        GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(widget));
        OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
        AdwTabView* this_view = orion_webview_tab_view_get_actual_view(view);

        if (target_page == dropped_page) {
            if (original_view == this_view) {
                persist_live_reorder_if_needed(drag, view, dropped_page);
            }
            return TRUE;
        }

        const int width = widget ? gtk_widget_get_width(widget) : 1;
        const bool insert_before = x < (width * 0.5);
        const int tgt_pos = adw_tab_view_get_page_position(this_view, target_page);
        const int src_pos = (original_view == this_view)
            ? adw_tab_view_get_page_position(original_view, dropped_page)
            : -1;

        int desired = insert_before ? tgt_pos : (tgt_pos + 1);
        if (src_pos >= 0 && src_pos < desired) {
            desired--;
        }
        const int n_pinned = adw_tab_view_get_n_pinned_pages(this_view);
        const int max_idx = (original_view == this_view) ? std::max(0, n_pinned - 1) : n_pinned;
        desired = std::clamp(desired, 0, max_idx);
        if (src_pos >= 0 && desired == src_pos) {
            persist_live_reorder_if_needed(drag, view, dropped_page);
            return TRUE;
        }

        orion_tab_anim_snapshot_positions(GTK_WIDGET(win));
        mark_drag_live_reordered(drag, false);
        if (original_view == this_view) {
            adw_tab_view_reorder_page(this_view, dropped_page, desired);
            orion_webview_tab_view_persist_page_order(view, dropped_page);
        } else {
            adw_tab_view_transfer_page(original_view, dropped_page, this_view, desired);
            orion_webview_tab_view_persist_page_order(view, dropped_page);
        }
        return TRUE;
    }
    return FALSE;
}

GdkContentProvider*
on_unpinned_tab_drag_source_prepare(GtkDragSource* self, gdouble x, gdouble y, gpointer user_data)
{
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(GTK_LIST_ITEM(user_data)));
    if (!page) return NULL;
    GdkContentProvider* prov = gdk_content_provider_new_typed(ADW_TYPE_TAB_PAGE, page);
    return prov;
}

static void
on_unpinned_tab_drag_cancel(GdkDrag* drag, GdkDragCancelReason reason, gpointer user_data)
{
    // Do not tear tabs into a new window on accidental/cancelled drags;
    // keep tab reordering smooth and predictable inside the current window.
    (void)drag;
    (void)reason;
    (void)user_data;
}


void
on_unpinned_tab_drag_source_drag_begin(GtkDragSource* self, GdkDrag* drag, gpointer user_data)
{
    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(widget)));
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);

    if (widget) {
        GdkPaintable* paintable = gtk_widget_paintable_new(widget);
        if (paintable) {
            gtk_drag_source_set_icon(self, paintable, 16, 16);
            g_object_unref(paintable);
        }
        gtk_widget_add_css_class(widget, "orion-tab-dragging");
    }

    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(GTK_LIST_ITEM(user_data)));
    if (page) {
        g_object_set_data_full(G_OBJECT(drag), "orion-dragged-tab-page", g_object_ref(page), g_object_unref);
        orion_tab_anim_set_dragged_page(page);
    }

    GWeakRef* weak_ref = g_new(GWeakRef, 1);
    g_weak_ref_init(weak_ref, orion_webview_tab_view_get_actual_view(view));
    
    g_object_set_data_full(G_OBJECT(drag), "orion-sidebar-tab-page-dnd-source", weak_ref, 
        [](gpointer data)
            {
                GWeakRef* weak_ref = static_cast<GWeakRef*>(data);
                g_weak_ref_clear(weak_ref);
                g_free(weak_ref);
            });

    g_signal_connect(drag, "cancel", G_CALLBACK(on_unpinned_tab_drag_cancel), user_data);
    
    gboolean* val = new gboolean(FALSE);
    g_object_set_data_full(G_OBJECT(drag), "should-create-new-window", val,
        [](gpointer data){ delete static_cast<gboolean*>(data); });
}

void
on_unpinned_tab_drag_source_drag_end(GtkDragSource* self, GdkDrag* drag, gpointer user_data)
{
    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    if (widget) {
        gtk_widget_remove_css_class(widget, "orion-tab-dragging");
    }
    orion_tab_anim_set_dragged_page(nullptr);

    if (widget && drag) {
        GtkRoot* root = gtk_widget_get_root(widget);
        AdwTabPage* dragged_page = ADW_TAB_PAGE(g_object_get_data(G_OBJECT(drag), "orion-dragged-tab-page"));
        if (root && MAIN_IS_WINDOW(root) && dragged_page) {
            persist_live_reorder_if_needed(drag, main_window_get_webview_tab_view(MAIN_WINDOW(root)), dragged_page);
        }
    }

    gboolean* val = static_cast<gboolean*>(g_object_get_data(G_OBJECT(drag), "should-create-new-window"));
    if(val)
    {
        if(*val)
        {
            MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self))));
            if(win)
            {
                orion::ProfileId profile_id = main_window_get_current_profile_id(win);
                orion::PrivateMode private_mode = main_window_get_private_mode(win);

                orion::CreateWindowQuery query{
                    .profile_id = profile_id,
                    .icon_name = "window-flat-symbolic",
                    .is_tab_group = true,
                    .is_private = (private_mode == orion::PrivateMode::yes),
                };

                GValue drop_val = G_VALUE_INIT;
                g_value_init(&drop_val, ADW_TYPE_TAB_PAGE);
                GError* err = NULL;
                if(!gdk_content_provider_get_value(gdk_drag_get_content(drag), &drop_val, &err))
                {
                    g_error_free(err);
                    g_value_unset(&drop_val);
                }
                else
                {
                    AdwTabPage* page = ADW_TAB_PAGE(g_value_get_object(&drop_val));
                    if(page)
                    {
                        //orion::log_debug("%i",G_OBJECT(page)->ref_count);
                        AdwTabView* view = orion_webview_tab_view_get_actual_view(main_window_get_webview_tab_view(win));

                        orion::gtk::WeakRefWrapper view_ref(view);
                        orion::gtk::WeakRefWrapper page_ref(page);

                        global_core_api->create_window(query,
                            [view_ref,page_ref,profile_id,private_mode](orion::CreateWindowReply reply){

                            VERIFY_LOG(reply.err);
                            MainWindow* new_win = main_window_new_from_backend(
                                g_application_get_default(), profile_id, reply.id, private_mode,
                                [page_ref, view_ref](MainWindow* new_win){
                                    OrionWebviewTabView* orion_webview_tab_view = main_window_get_webview_tab_view(new_win);
                                    
                                    orion::gtk::GObjectPtr view_strong = view_ref.lock();
                                    orion::gtk::GObjectPtr page_strong = page_ref.lock();
                                    AdwTabView* old_view = ADW_TAB_VIEW(view_strong.get());
                                    AdwTabPage* page = ADW_TAB_PAGE(page_strong.get());

                                    if(old_view && page)
                                    {
                                        orion_webview_tab_view_transfer_page(orion_webview_tab_view, page, 0, old_view, false, false);
                                    }
                                });

                            gtk_window_present(GTK_WINDOW(new_win));
                        });
                    }
                }
            }
        }
    }
}

gboolean
on_unpinned_tab_drop_target_drop(GtkDropTarget* self, const GValue* val, gdouble x, gdouble y, gpointer user_data)
{
    GtkWidget* row_widget = orion_tab_anim_box_unwrap(gtk_list_item_get_child(GTK_LIST_ITEM(user_data)));
    clear_tab_dnd_highlights(row_widget);

    //relies on existing in the same address space as all other windows
    GdkDrag* drag = gdk_drop_get_drag(gtk_drop_target_get_current_drop(self));
    if (!drag) return FALSE;
    GWeakRef* weak_ref = (GWeakRef*)g_object_get_data(G_OBJECT(drag), "orion-sidebar-tab-page-dnd-source");
    if (!weak_ref) return FALSE;

    AdwTabView* original_view = ADW_TAB_VIEW(g_weak_ref_get(weak_ref));

    if(original_view)
    {
        defer([original_view]{ g_object_unref(original_view); });
        
        GtkListItem* list_item = GTK_LIST_ITEM(user_data);
        AdwTabPage* target_page = ADW_TAB_PAGE(gtk_list_item_get_item(list_item));
        AdwTabPage* dropped_page = ADW_TAB_PAGE(g_value_get_object(val));
        if (!target_page || !dropped_page) return TRUE;

        GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(widget));
        OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
        AdwTabView* this_view = orion_webview_tab_view_get_actual_view(view);

        if (target_page == dropped_page) {
            if (original_view == this_view) {
                persist_live_reorder_if_needed(drag, view, dropped_page);
            }
            return TRUE;
        }

        bool show_nested_tabs = get_window_show_nested_tabs(widget);
        bool drop_into_group = false;

        GtkListView* listview = GTK_LIST_VIEW(gtk_widget_get_ancestor(widget, GTK_TYPE_LIST_VIEW));
        if(!listview) return FALSE;

        const bool is_horizontal = gtk_orientable_get_orientation(GTK_ORIENTABLE(listview)) == GTK_ORIENTATION_HORIZONTAL;
        const double pos = is_horizontal ? x : y;
        const double max_pos = std::max(1.0, static_cast<double>(is_horizontal ? gtk_widget_get_width(widget) : gtk_widget_get_height(widget)));

        const int tgt_pos = adw_tab_view_get_page_position(this_view, target_page);
        const int src_pos = (original_view == this_view)
            ? adw_tab_view_get_page_position(original_view, dropped_page)
            : -1;

        int dropped_pos = tgt_pos;

        if(!is_horizontal && show_nested_tabs && pos >= max_pos / 3.0 && pos <= max_pos * 2.0 / 3.0)
        {
            OrionWebviewTabContainer* dropped_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(dropped_page));
            orion::TabId dropped_page_parent_id = orion_webview_tab_container_get_parent_id(dropped_container);
            OrionWebviewTabContainer* target_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(target_page));
            orion::TabId target_page_id = orion_webview_tab_container_get_id(target_container);
            if(dropped_page_parent_id == target_page_id) {
                persist_live_reorder_if_needed(drag, view, dropped_page);
                return TRUE;
            }
            drop_into_group = true;
        }
        else
        {
            const bool insert_before = (!is_horizontal && show_nested_tabs)
                ? (pos < max_pos / 3.0)
                : (pos < max_pos * 0.5);

            int desired = insert_before ? tgt_pos : (tgt_pos + 1);
            if (src_pos >= 0 && src_pos < desired) {
                desired--;
            }

            const int n_pinned = adw_tab_view_get_n_pinned_pages(this_view);
            const int n_pages = adw_tab_view_get_n_pages(this_view);
            const int max_idx = (original_view == this_view) ? std::max(n_pinned, n_pages - 1) : n_pages;
            desired = std::clamp(desired, n_pinned, max_idx);

            if (src_pos >= 0 && desired == src_pos) {
                persist_live_reorder_if_needed(drag, view, dropped_page);
                return TRUE;
            }
            dropped_pos = desired;
        }

        // n_pinned_tabs should already be accounted for in dropped_pos
        mark_drag_live_reordered(drag, false);
        orion_webview_tab_view_transfer_page(
            view, dropped_page, dropped_pos, original_view, show_nested_tabs, drop_into_group
        );
        
        return TRUE;
    }
    return FALSE;
}

GdkDragAction
on_tab_drop_target_motion(GtkDropTarget* self, gdouble x, gdouble y, gpointer user_data)
{
    GtkListItem* listitem = GTK_LIST_ITEM(user_data);
    GtkWidget* widget = orion_tab_anim_box_unwrap(gtk_list_item_get_child(listitem));
    if (!widget) return GDK_ACTION_MOVE;

    clear_tab_dnd_highlights(widget);

    GtkWidget* gridview = gtk_widget_get_ancestor(widget, GTK_TYPE_GRID_VIEW);
    GtkWidget* listview = gtk_widget_get_ancestor(widget, GTK_TYPE_LIST_VIEW);
    const bool is_horizontal = (gridview != nullptr) ||
        (listview != nullptr && gtk_orientable_get_orientation(GTK_ORIENTABLE(listview)) == GTK_ORIENTATION_HORIZONTAL);
    const double max_pos = std::max(1.0, static_cast<double>(
        is_horizontal ? gtk_widget_get_width(widget) : gtk_widget_get_height(widget)));
    const double coord = is_horizontal ? x : y;
    const bool show_nested = (!is_horizontal && !gridview) ? get_window_show_nested_tabs(widget) : false;

    if (GdkDrop* drop = gtk_drop_target_get_current_drop(self)) {
        if (GdkDrag* drag = gdk_drop_get_drag(drop)) {
            AdwTabPage* dragged_page = ADW_TAB_PAGE(g_object_get_data(G_OBJECT(drag), "orion-dragged-tab-page"));
            AdwTabPage* target_page = ADW_TAB_PAGE(gtk_list_item_get_item(listitem));
            if (dragged_page && dragged_page == target_page) {
                return GDK_ACTION_MOVE;
            }

            if (dragged_page && target_page) {
                GtkRoot* root = gtk_widget_get_root(widget);
                AdwTabView* original_view = get_drag_source_tab_view(drag);
                if (original_view) {
                    defer([original_view]{ g_object_unref(original_view); });
                    if (root && MAIN_IS_WINDOW(root)) {
                        MainWindow* win = MAIN_WINDOW(root);
                        OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
                        AdwTabView* this_view = orion_webview_tab_view_get_actual_view(view);
                        const bool same_pin_bucket =
                            (!!adw_tab_page_get_pinned(dragged_page) == !!adw_tab_page_get_pinned(target_page));

                        if (original_view == this_view && same_pin_bucket) {
                            const bool in_nested_zone =
                                show_nested && coord >= max_pos / 3.0 && coord <= max_pos * 2.0 / 3.0;
                            if (in_nested_zone) {
                                gtk_widget_add_css_class(widget, "dnd-highlight-whole");
                                return GDK_ACTION_MOVE;
                            }

                            const int src_pos = adw_tab_view_get_page_position(this_view, dragged_page);
                            const int tgt_pos = adw_tab_view_get_page_position(this_view, target_page);
                            if (src_pos >= 0 && tgt_pos >= 0 && src_pos != tgt_pos) {
                                const bool crosses_threshold = (src_pos < tgt_pos)
                                    ? (coord >= max_pos * 0.25)
                                    : (coord <= max_pos * 0.75);
                                if (crosses_threshold) {
                                    try_live_reorder_tab(drag, win, this_view, dragged_page, tgt_pos);
                                }
                            }
                            // Same-window live reordering slides tabs smoothly; skip static bar highlights.
                            return GDK_ACTION_MOVE;
                        }
                    }
                }
            }
        }
    }

    if (is_horizontal) {
        gtk_widget_add_css_class(widget, (x < max_pos * 0.5) ? "dnd-highlight-left-static" : "dnd-highlight-right-static");
    } else if (show_nested) {
        if (y < max_pos / 3.0) {
            gtk_widget_add_css_class(widget, "dnd-highlight-top");
        } else if (y > max_pos * 2.0 / 3.0) {
            gtk_widget_add_css_class(widget, "dnd-highlight-bottom");
        } else {
            gtk_widget_add_css_class(widget, "dnd-highlight-whole");
        }
    } else {
        gtk_widget_add_css_class(widget, (y < max_pos * 0.5) ? "dnd-highlight-top" : "dnd-highlight-bottom");
    }

    return GDK_ACTION_MOVE;
}

GdkDragAction
on_tab_drop_target_leave(GtkDropTarget* self, gdouble x, gdouble y, gpointer user_data)
{
    GtkListItem* listitem = GTK_LIST_ITEM(user_data);
    GtkWidget* widget = orion_tab_anim_box_unwrap(gtk_list_item_get_child(listitem));
    clear_tab_dnd_highlights(widget);

    return GDK_ACTION_MOVE;
}

static int
compute_nearest_tab_insert_index(GtkWidget* container, AdwTabView* this_view, gdouble x, gdouble y)
{
    const int n_pinned = adw_tab_view_get_n_pinned_pages(this_view);
    const int n_pages = adw_tab_view_get_n_pages(this_view);
    if (!container || n_pages <= n_pinned) {
        return n_pages;
    }

    // Find the listview inside/at container to inspect actual row positions
    GtkListView* listview = GTK_IS_LIST_VIEW(container)
        ? GTK_LIST_VIEW(container)
        : GTK_LIST_VIEW(gtk_widget_get_ancestor(container, GTK_TYPE_LIST_VIEW));
    if (!listview) {
        if (GtkWidget* sb = gtk_widget_get_ancestor(container, APP_SIDEBAR_TYPE)) {
            listview = sidebar_get_tabs_list_view(APP_SIDEBAR(sb));
        }
    }
    if (!listview) {
        // Walk children to find a GtkListView (e.g., tabs_list_view inside the outer Box)
        for (GtkWidget* ch = gtk_widget_get_first_child(container); ch != nullptr; ch = gtk_widget_get_next_sibling(ch)) {
            if (GTK_IS_LIST_VIEW(ch)) {
                listview = GTK_LIST_VIEW(ch);
                break;
            }
        }
    }
    if (!listview) {
        return n_pages;
    }

    const bool is_horizontal = gtk_orientable_get_orientation(GTK_ORIENTABLE(listview)) == GTK_ORIENTATION_HORIZONTAL;
    int idx = 0;
    for (GtkWidget* row = gtk_widget_get_first_child(GTK_WIDGET(listview)); row != nullptr; row = gtk_widget_get_next_sibling(row)) {
        if (!gtk_widget_get_visible(row)) continue;
        graphene_rect_t bounds;
        if (gtk_widget_compute_bounds(row, container, &bounds)) {
            const double center = is_horizontal
                ? (bounds.origin.x + bounds.size.width * 0.5)
                : (bounds.origin.y + bounds.size.height * 0.5);
            const double coord = is_horizontal ? x : y;
            if (coord < center) {
                return std::clamp(n_pinned + idx, n_pinned, n_pages);
            }
        }
        idx++;
    }
    return n_pages;
}

gboolean
on_tabs_list_view_drop_target_drop(GtkDropTarget* self, const GValue* val, gdouble x, gdouble y, gpointer user_data)
{
    //relies on existing in the same address space as all other windows
    GdkDrag* drag = gdk_drop_get_drag(gtk_drop_target_get_current_drop(self));
    if (!drag) return FALSE;
    GWeakRef* weak_ref = (GWeakRef*)g_object_get_data(G_OBJECT(drag), "orion-sidebar-tab-page-dnd-source");
    if (!weak_ref) return FALSE;

    AdwTabView* original_view = ADW_TAB_VIEW(g_weak_ref_get(weak_ref));
    if(original_view)
    {
        defer([original_view]{ g_object_unref(original_view); });
        GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(widget));
        OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
        AdwTabView* this_view = orion_webview_tab_view_get_actual_view(view);
        AdwTabPage* page = ADW_TAB_PAGE(g_value_get_object(val));
        if (!page) return FALSE;

        const int n_pinned = adw_tab_view_get_n_pinned_pages(this_view);
        const int n_pages = adw_tab_view_get_n_pages(this_view);
        const int src_pos = (original_view == this_view)
            ? adw_tab_view_get_page_position(original_view, page)
            : -1;

        int pos = compute_nearest_tab_insert_index(widget, this_view, x, y);
        if (src_pos >= 0 && src_pos < pos) {
            pos--;
        }
        const int max_idx = (original_view == this_view) ? std::max(n_pinned, n_pages - 1) : n_pages;
        pos = std::clamp(pos, n_pinned, max_idx);
        if (src_pos >= 0 && pos == src_pos) {
            persist_live_reorder_if_needed(drag, view, page);
            return TRUE;
        }

        bool show_nested_tabs = get_window_show_nested_tabs(widget);
        mark_drag_live_reordered(drag, false);
        orion_webview_tab_view_transfer_page(view, page, pos, original_view, show_nested_tabs, false);
        return TRUE;
    }
    return FALSE;
}

GdkDragAction
on_tabs_list_view_drop_target_motion(GtkDropTarget* self, gdouble x, gdouble y, gpointer user_data)
{
    GdkDrop* drop = gtk_drop_target_get_current_drop(self);
    GdkDrag* drag = drop ? gdk_drop_get_drag(drop) : nullptr;
    if (!drag) return GDK_ACTION_MOVE;

    AdwTabPage* dragged_page = ADW_TAB_PAGE(g_object_get_data(G_OBJECT(drag), "orion-dragged-tab-page"));
    if (!dragged_page || adw_tab_page_get_pinned(dragged_page)) return GDK_ACTION_MOVE;

    AdwTabView* original_view = get_drag_source_tab_view(drag);
    if (!original_view) return GDK_ACTION_MOVE;
    defer([original_view]{ g_object_unref(original_view); });

    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    GtkRoot* root = widget ? gtk_widget_get_root(widget) : nullptr;
    if (!root || !MAIN_IS_WINDOW(root)) return GDK_ACTION_MOVE;

    MainWindow* win = MAIN_WINDOW(root);
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    AdwTabView* this_view = orion_webview_tab_view_get_actual_view(view);
    if (original_view != this_view) return GDK_ACTION_MOVE;

    const int n_pinned = adw_tab_view_get_n_pinned_pages(this_view);
    const int n_pages = adw_tab_view_get_n_pages(this_view);
    const int src_pos = adw_tab_view_get_page_position(this_view, dragged_page);
    if (src_pos < n_pinned || n_pages <= n_pinned + 1) return GDK_ACTION_MOVE;

    int pos = compute_nearest_tab_insert_index(widget, this_view, x, y);
    if (src_pos < pos) pos--;
    pos = std::clamp(pos, n_pinned, n_pages - 1);
    if (pos != src_pos) {
        try_live_reorder_tab(drag, win, this_view, dragged_page, pos);
    }
    return GDK_ACTION_MOVE;
}

GdkDragAction
on_tabs_list_view_drop_target_leave(GtkDropTarget* self, gdouble x, gdouble y, gpointer user_data)
{
    return GDK_ACTION_MOVE;
}

void
on_tab_event_controller_motion_enter(GtkListItem* item)
{
    GtkWidget* box = orion_tab_anim_box_unwrap(gtk_list_item_get_child(item));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(box)));
    if(!win) return;

    ensure_sidebar_tab_sleeping_watcher(item, /*rebind_if_exists=*/false);

    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    GtkWidget* page_child = page ? adw_tab_page_get_child(page) : nullptr;
    OrionWebviewTabContent* content = (page_child && ORION_IS_WEBVIEW_TAB_CONTAINER(page_child))
        ? orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(page_child))
        : nullptr;

    // Chrome-style vertical tabs: suppress flickering tab_preview popovers and use native tooltip
    GtkWidget* sidebar_widget = gtk_widget_get_ancestor(box, APP_SIDEBAR_TYPE);
    if (sidebar_widget && sidebar_get_sidebar_layout(APP_SIDEBAR(sidebar_widget))) {
        std::string tooltip = format_sidebar_tab_tooltip(page, content);
        gtk_widget_set_tooltip_text(box, tooltip.empty() ? NULL : tooltip.c_str());
        return;
    }

    GAction* setting = g_action_map_lookup_action(G_ACTION_MAP(win), "show-tab-preview-on-hover");
    GVariant* var = g_action_get_state(setting);
    defer([var]{ g_variant_unref(var); });
    if(!g_variant_get_boolean(var)) {
        std::string tooltip = format_sidebar_tab_tooltip(page, content);
        gtk_widget_set_tooltip_text(box, tooltip.empty() ? NULL : tooltip.c_str());
        return;
    }

    const bool is_sleeping = content && (orion_webview_tab_content_get_is_suspended(content) != FALSE);
    if (is_sleeping) {
        std::string tooltip = format_sidebar_tab_tooltip(page, content);
        gtk_widget_set_tooltip_text(box, tooltip.empty() ? NULL : tooltip.c_str());
    } else {
        gtk_widget_set_tooltip_text(box, NULL);
    }

    if (!page || !page_child || !ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) return;

    GtkPopover* popover = GTK_POPOVER(gtk_widget_get_prev_sibling(gtk_widget_get_last_child(box)));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(page_child);

    if(adw_tab_page_get_pinned(page))
    {
        gtk_popover_set_offset(popover, 0, 8);
    }
    else
    {
        gtk_popover_set_offset(popover, 24, 0);
    }
    if(!gtk_list_item_get_selected(item))
    {
        if (GdkTexture* cached_thumb = orion_webview_tab_container_get_overview_thumbnail(container))
        {
            if (gtk_widget_is_drawable(box) && gtk_widget_get_root(GTK_WIDGET(popover)))
            {
                GtkWidget* inner_box = gtk_popover_get_child(popover);
                g_return_if_fail(GTK_IS_BOX(inner_box));
                GtkWidget* clamp = gtk_widget_get_first_child(inner_box);
                g_return_if_fail(ADW_IS_CLAMP(clamp));
                GtkPicture* picture = GTK_PICTURE(gtk_widget_get_first_child(clamp));
                g_return_if_fail(GTK_IS_PICTURE(picture));
                gtk_picture_set_paintable(picture, GDK_PAINTABLE(cached_thumb));
                gtk_popover_popup(popover);
            }
            return;
        }

        orion::gtk::WeakRefWrapper popover_ref(popover);
        orion::gtk::WeakRefWrapper box_ref(box);
        orion::TabId id = orion_webview_tab_container_get_id(container);

        global_core_api->get_tabs({id},
            [box_ref, popover_ref](orion::GetTabsReply reply){
                VERIFY_LOG(reply.err);

                if(reply.tabs.empty()) return;

                std::vector<uint8_t>& image_data = reply.tabs.at(0).snapshot_image;

                auto popover_strong = popover_ref.lock();
                if(!popover_strong) return;
                GtkPopover* popover = GTK_POPOVER(popover_strong.get());

                auto box_strong = box_ref.lock();
                if(!box_strong) return;
                GtkWidget* box = GTK_WIDGET(box_strong.get());
                if(!gtk_widget_is_drawable(box)) return;

                if(!gtk_widget_get_root(GTK_WIDGET(popover)))
                {
                    //NOTE: this is known to be reached when cancelling a tab dnd operation over itself,
                    //the tab will get transferred, which will cause the popover to lose its root widget while our async callbacks go through
                    orion::log_debug("on_tab_event_controller_motion_enter: attempting to popup popover, but it is not inside the widget structure");
                    return;
                }

                GtkWidget* inner_box = gtk_popover_get_child(popover);
                g_return_if_fail(GTK_IS_BOX(inner_box));
                GtkWidget* clamp = gtk_widget_get_first_child(inner_box);
                g_return_if_fail(ADW_IS_CLAMP(clamp));
                GtkPicture* picture = GTK_PICTURE(gtk_widget_get_first_child(clamp));
                g_return_if_fail(GTK_IS_PICTURE(picture));
                if(image_data.size())
                {
                    GError* err = NULL;
                    GdkTexture* texture = orion::gtk::load_scaled_texture_from_bytes_in_process(
                        reinterpret_cast<const uint8_t*>(image_data.data()), image_data.size(), 960, 600, 4096);
                    if(!texture)
                    {
                        GBytes* image_bytes = g_bytes_new_static(image_data.data(), image_data.size());
                        defer([image_bytes]{ g_bytes_unref(image_bytes); });
                        texture = gdk_texture_new_from_bytes(image_bytes, &err);
                    }
                    if(err || !texture)
                    {
                        if (err) {
                            orion::log_debug("on_tab_event_controller_motion_enter while attempting to create texture from backend data: %s ", err->message);
                            g_error_free(err);
                        }
                        return;
                    }
                    defer([texture]{ g_object_unref(texture); });
                    gtk_picture_set_paintable(picture, GDK_PAINTABLE(texture));
                }
                gtk_popover_popup(popover);
            });
    }
    else
    {
        gtk_popover_popup(popover);
    }
}

void
on_new_tab_button_secondary_pressed(GtkGestureClick* click, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
}

void
on_new_tab_button_secondary_released(GtkGestureClick* click, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    GtkPopoverMenu* popover_menu = sidebar_get_new_tab_button_popover_menu(sidebar);
    // the same context menu as for blank space in tabs list view
    blank_space_secondary_released_cb(click, x, y, sidebar, popover_menu);
}

void
on_new_window_button_clicked(GtkButton* button, gpointer user_data)
{
    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(button)));
    g_action_group_activate_action(G_ACTION_GROUP(main_window), "new-saved-window", NULL);
}

void
on_tabs_list_view_row_secondary_pressed(GtkGestureClick* click, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    orion::log_verbose("sidebar: on_tabs_list_view_row_secondary_pressed");
    gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
}

static void
tab_list_item_right_click_cb(GtkListItem* list_item, gdouble x, gdouble y)
{
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(list_item));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    orion::TabId tab_id = orion_webview_tab_container_get_id(container);

    GtkWidget* row = orion_tab_anim_box_unwrap(gtk_list_item_get_child(list_item));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(row));

    GdkRectangle rect = {.x = (int)x, .y = (int)y, .width = 1, .height = 1};

    // See popup_tabbar_tab_popover_menu in main_window.cpp for very similar code
    orion::GetOtherTabIdsQuery other_tab_ids_query{};
    other_tab_ids_query.exclude_tab_id = tab_id;

    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper tab_page_weak(page);
    //relies on popover menu being the last child of the row widget
    orion::gtk::WeakRefWrapper popover_weak(gtk_widget_get_last_child(row));

    global_core_api->get_other_tab_ids(other_tab_ids_query, [win_weak,tab_page_weak,popover_weak,rect](orion::GetOtherTabIdsReply reply){
        VERIFY_LOG(reply.err);

        auto win_strong = win_weak.lock();
        if (!win_strong) return;
        MainWindow* win = MAIN_WINDOW(win_strong.get());

        auto tab_page_strong = tab_page_weak.lock();
        if (!tab_page_strong) return;
        AdwTabPage* tab_page = ADW_TAB_PAGE(tab_page_strong.get());

        OrionWebviewTabView* orion_webview_tab_view = main_window_get_webview_tab_view(win);
        AdwTabView* tab_view = orion_webview_tab_view_get_actual_view(orion_webview_tab_view);

        // create menu on the heap and do not unref it until inside the async callback
        GMenu* menu = g_menu_new();
        
        orion::gtk::fill_tab_context_menu(menu, win, tab_view, tab_page, reply, orion::gtk::CreateTabContextMenuType::sidebar,
            [popover_weak,rect,menu](orion::Error err){
                defer([menu]{ g_object_unref(menu); });
                VERIFY_LOG(err);

                auto popover_strong = popover_weak.lock();
                if (!popover_strong) return;
                GtkWidget* popover = GTK_WIDGET(popover_strong.get());

                gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
                gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
                gtk_popover_menu_set_menu_model(GTK_POPOVER_MENU(popover), G_MENU_MODEL(menu));
                gtk_popover_popup(GTK_POPOVER(popover));
            });
    });
}

void
on_tabs_list_view_row_secondary_released(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    orion::log_verbose("sidebar: on_tabs_list_view_row_secondary_released");
    GtkListItem* list_item = GTK_LIST_ITEM(user_data);
    tab_list_item_right_click_cb(list_item, x, y);
}

void
on_pinned_tabs_list_view_item_secondary_pressed(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    orion::log_verbose("sidebar: on_pinned_tabs_list_view_item_secondary_pressed");
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    GtkListItem* list_item = GTK_LIST_ITEM(user_data);
    tab_list_item_right_click_cb(list_item, x, y);
}

void
on_tabs_list_view_row_middle_released(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    GtkListItem* list_item = GTK_LIST_ITEM(user_data);
    GtkWidget* widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(widget));
    close_tab_page_of_list_item(main_window, list_item);
}

void
on_tab_expander_notify_expanded(GtkExpander* expander, GParamSpec* pspec, gpointer user_data)
{
    bool expanded = gtk_expander_get_expanded(expander);

    //roundabout way of obtaining a reference to the selection model but I would have to refactor for a signal list item factory otherwise
    GtkListItem* item = GTK_LIST_ITEM(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    if(!page) return;
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(container)));
    if(!win) return;
    Sidebar* sidebar = main_window_get_sidebar(win);
    GtkListView* view = sidebar_get_tabs_list_view(sidebar);
    OrionTabSelectionModel* model = ORION_TAB_SELECTION_MODEL(gtk_list_view_get_model(view));

    orion_tab_selection_model_set_item_expanded(model, gtk_list_item_get_position(item), expanded);
}

void
on_tab_expander_notify_root(GtkExpander* expander, GParamSpec* pspec, gpointer user_data)
{
    GActionMap* win = G_ACTION_MAP(gtk_widget_get_root(GTK_WIDGET(expander)));
    if(win)
    {
        GBinding* old_binding = G_BINDING(g_object_get_data(G_OBJECT(expander), "visible-binding"));
        if(old_binding) g_binding_unbind(old_binding);
        GAction* action = g_action_map_lookup_action(win, "show-nested-tabs");
        GBinding* binding = g_object_bind_property_full(action, "state", expander, "visible", G_BINDING_DEFAULT, orion::gtk::action_state_to_bool_transform, NULL, NULL, NULL);


        g_object_set_data(G_OBJECT(expander), "visible-binding", binding);

        GVariant* state = g_action_get_state(action);
        defer([state]{ g_variant_unref(state); });
        gtk_widget_set_visible(GTK_WIDGET(expander), g_variant_get_boolean(state));
    }
}

void
on_tab_favicon_notify_root(GtkImage* favicon, GParamSpec* pspec, gpointer user_data)
{
    GActionMap* win = G_ACTION_MAP(gtk_widget_get_root(GTK_WIDGET(favicon)));
    if(win)
    {
        GBinding* old_binding = G_BINDING(g_object_get_data(G_OBJECT(favicon), "visible-binding"));
        if(old_binding) g_binding_unbind(old_binding);
        GAction* action = g_action_map_lookup_action(win, "show-favicons-inside-tabs");
        GBinding* binding = g_object_bind_property_full(action, "state", favicon, "visible", G_BINDING_DEFAULT, orion::gtk::action_state_to_bool_transform, NULL, NULL, NULL);


        g_object_set_data(G_OBJECT(favicon), "visible-binding", binding);

        GVariant* state = g_action_get_state(action);
        defer([state]{ g_variant_unref(state); });
        gtk_widget_set_visible(GTK_WIDGET(favicon), g_variant_get_boolean(state));
    }
}

static gboolean
tab_title_or_fallback_transform(GBinding* binding, const GValue* from_value, GValue* to_value, gpointer user_data)
{
    const char* title = g_value_get_string(from_value);
    if (!title || title[0] == '\0') {
        g_value_set_static_string(to_value, _("New Tab"));
    } else {
        g_value_set_string(to_value, title);
    }
    return TRUE;
}

void
on_tab_title_notify_root(GtkLabel* label, GParamSpec* pspec, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(label)));
    if (!win) return;

    GtkListItem* item = GTK_LIST_ITEM(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    if (!page) return;

    ensure_sidebar_tab_sleeping_watcher(item, /*rebind_if_exists=*/true);

    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));

    const char* title = adw_tab_page_get_title(page);

    orion::log_verbose("sidebar: on_tab_title_notify_root: page_title=%s content=%p label=%p",
        title, container, label
    );

    GBinding* old_binding = G_BINDING(g_object_get_data(G_OBJECT(label), "title-binding"));
    if (old_binding) g_binding_unbind(old_binding);

    GBinding* binding = g_object_bind_property_full(
        container, "tab-title",
        label, "label",
        GBindingFlags(G_BINDING_DEFAULT | G_BINDING_SYNC_CREATE), // SYNC_CREATE is needed to work correctly
        tab_title_or_fallback_transform,
        NULL, // no "from" transform
        NULL, // user data
        NULL  // destroy notify
    );

    g_object_set_data(G_OBJECT(label), "title-binding", binding);
}

bool
get_tab_expander_expanded(GtkListItem* item)
{
    if(item)
    {
        AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
        if(!page) return false;
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));

        
        return orion_webview_tab_container_get_group_expanded(container);
    }
    else
    {
        return false;
    }
}

bool
get_tab_icon_visible(GtkListItem* item)
{
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    if(!page) return true;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(adw_tab_page_get_child(page)));
    Sidebar* sidebar = main_window_get_sidebar(win);

    return sidebar_get_show_favicons_inside_tabs(sidebar);
}

void
on_tab_state_flags_changed(GtkPopover* tab_preview, GtkStateFlags old_flags, GtkWidget* tab_box)
{
    (void)old_flags;
    GtkStateFlags flags = gtk_widget_get_state_flags(tab_box);
    if(!(flags & GTK_STATE_FLAG_PRELIGHT))
    {
        gtk_popover_popdown(tab_preview);
    }
}

// ============================================================================
// OrionTabsTransformBin: GPU-only translation wrapper (zero layout thrash)
// ============================================================================

struct _OrionTabsTransformBin {
    GtkWidget parent_instance;
    GtkWidget* child;
    float offset_x;
    float offset_y;
};

G_DEFINE_TYPE(OrionTabsTransformBin, orion_tabs_transform_bin, GTK_TYPE_WIDGET)

enum {
    TRANSFORM_BIN_PROP_0,
    TRANSFORM_BIN_PROP_CHILD,
    TRANSFORM_BIN_N_PROPS,
};

static GParamSpec* transform_bin_props[TRANSFORM_BIN_N_PROPS] = { nullptr };

static GtkSizeRequestMode
orion_tabs_transform_bin_get_request_mode(GtkWidget* widget)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(widget);
    if (self->child) {
        return gtk_widget_get_request_mode(self->child);
    }
    return GTK_SIZE_REQUEST_CONSTANT_SIZE;
}

static void
orion_tabs_transform_bin_measure(
    GtkWidget* widget,
    GtkOrientation orientation,
    int for_size,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(widget);
    if (self->child && gtk_widget_should_layout(self->child)) {
        gtk_widget_measure(
            self->child, orientation, for_size, minimum, natural, minimum_baseline, natural_baseline);
    } else {
        *minimum = 0;
        *natural = 0;
        if (minimum_baseline) *minimum_baseline = -1;
        if (natural_baseline) *natural_baseline = -1;
    }
}

static void
orion_tabs_transform_bin_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(widget);
    if (self->child && gtk_widget_should_layout(self->child)) {
        gtk_widget_allocate(self->child, width, height, baseline, nullptr);
    }
}

static void
orion_tabs_transform_bin_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(widget);
    if (!self->child || !gtk_widget_get_visible(self->child)) return;

    if (std::fabs(self->offset_x) > 0.01f || std::fabs(self->offset_y) > 0.01f) {
        gtk_snapshot_save(snapshot);
        const graphene_point_t pt = GRAPHENE_POINT_INIT(self->offset_x, self->offset_y);
        gtk_snapshot_translate(snapshot, &pt);
        gtk_widget_snapshot_child(widget, self->child, snapshot);
        gtk_snapshot_restore(snapshot);
    } else {
        gtk_widget_snapshot_child(widget, self->child, snapshot);
    }
}

static void
orion_tabs_transform_bin_set_property(
    GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(object);
    switch (prop_id) {
        case TRANSFORM_BIN_PROP_CHILD:
            orion_tabs_transform_bin_set_child(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_tabs_transform_bin_get_property(
    GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(object);
    switch (prop_id) {
        case TRANSFORM_BIN_PROP_CHILD:
            g_value_set_object(value, self->child);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_tabs_transform_bin_dispose(GObject* object)
{
    OrionTabsTransformBin* self = ORION_TABS_TRANSFORM_BIN(object);
    g_clear_pointer(&self->child, gtk_widget_unparent);
    G_OBJECT_CLASS(orion_tabs_transform_bin_parent_class)->dispose(object);
}

static void
orion_tabs_transform_bin_class_init(OrionTabsTransformBinClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->set_property = orion_tabs_transform_bin_set_property;
    object_class->get_property = orion_tabs_transform_bin_get_property;
    object_class->dispose = orion_tabs_transform_bin_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->get_request_mode = orion_tabs_transform_bin_get_request_mode;
    widget_class->measure = orion_tabs_transform_bin_measure;
    widget_class->size_allocate = orion_tabs_transform_bin_size_allocate;
    widget_class->snapshot = orion_tabs_transform_bin_snapshot;

    transform_bin_props[TRANSFORM_BIN_PROP_CHILD] = g_param_spec_object(
        "child",
        nullptr,
        nullptr,
        GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, TRANSFORM_BIN_N_PROPS, transform_bin_props);
}

static void
orion_tabs_transform_bin_init(OrionTabsTransformBin* self)
{
    self->child = nullptr;
    self->offset_x = 0.0f;
    self->offset_y = 0.0f;
}

GtkWidget*
orion_tabs_transform_bin_get_child(OrionTabsTransformBin* self)
{
    g_return_val_if_fail(ORION_IS_TABS_TRANSFORM_BIN(self), nullptr);
    return self->child;
}

void
orion_tabs_transform_bin_set_child(OrionTabsTransformBin* self, GtkWidget* child)
{
    g_return_if_fail(ORION_IS_TABS_TRANSFORM_BIN(self));
    if (self->child == child) return;

    g_clear_pointer(&self->child, gtk_widget_unparent);
    if (child) {
        self->child = child;
        gtk_widget_set_parent(child, GTK_WIDGET(self));
    }

    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), transform_bin_props[TRANSFORM_BIN_PROP_CHILD]);
}

void
orion_tabs_transform_bin_set_offset(OrionTabsTransformBin* self, float offset_x, float offset_y)
{
    g_return_if_fail(ORION_IS_TABS_TRANSFORM_BIN(self));
    if (std::fabs(self->offset_x - offset_x) < 0.01f && std::fabs(self->offset_y - offset_y) < 0.01f) {
        return;
    }
    self->offset_x = offset_x;
    self->offset_y = offset_y;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

float
orion_tabs_transform_bin_get_offset_x(OrionTabsTransformBin* self)
{
    g_return_val_if_fail(ORION_IS_TABS_TRANSFORM_BIN(self), 0.0f);
    return self->offset_x;
}

float
orion_tabs_transform_bin_get_offset_y(OrionTabsTransformBin* self)
{
    g_return_val_if_fail(ORION_IS_TABS_TRANSFORM_BIN(self), 0.0f);
    return self->offset_y;
}

// ============================================================================
// Vertical Tab Bar Overscroll (Apple-style hyperbolic rubberband + spring)
// ============================================================================

namespace {

constexpr double kVerticalOverscrollMaxPullPx = 54.0;
constexpr double kVerticalOverscrollWheelStepPx = 28.0;
constexpr guint kVerticalOverscrollWheelDebounceMs = 90;
constexpr guint kVerticalOverscrollTouchpadSafetyMs = 2000;
constexpr cirruskit::SpringConfig kVerticalOverscrollSpringConfig{420.0f, 34.0f, 1.0f};
constexpr const char* kVerticalOverscrollStateKey = "orion-vertical-tabs-overscroll-state";

double
damped_rubberband(double raw, double max_pull)
{
    if (raw == 0.0) return 0.0;
    return (max_pull * raw) / (max_pull + std::fabs(raw));
}

double
inverse_rubberband(double damped, double max_pull)
{
    if (damped == 0.0) return 0.0;
    const double a = std::min(std::fabs(damped), max_pull - 0.5);
    const double raw = (a * max_pull) / std::max(0.5, max_pull - a);
    return (damped >= 0.0) ? raw : -raw;
}

struct VerticalTabsOverscrollState {
    GWeakRef scrolled_weak;
    GWeakRef bin_weak;
    double raw_y = 0.0;
    double overscroll_y = 0.0;
    bool locked_horizontal = false;
    bool gesture_axis_decided = false;
    cirruskit::Spring spring;
    guint tick_id = 0;
    gint64 last_tick_us = 0;
    guint debounce_timer_id = 0;

    VerticalTabsOverscrollState(GtkScrolledWindow* sw, OrionTabsTransformBin* bin)
    {
        g_weak_ref_init(&scrolled_weak, sw);
        g_weak_ref_init(&bin_weak, bin);
        spring.snap(0.0f);
    }

    ~VerticalTabsOverscrollState()
    {
        stop_all(false);
        g_weak_ref_clear(&scrolled_weak);
        g_weak_ref_clear(&bin_weak);
    }

    void clear_debounce_timer()
    {
        if (debounce_timer_id != 0) {
            g_source_remove(debounce_timer_id);
            debounce_timer_id = 0;
        }
    }

    void stop_spring_tick()
    {
        if (tick_id != 0) {
            if (GtkWidget* bin = GTK_WIDGET(g_weak_ref_get(&bin_weak))) {
                gtk_widget_remove_tick_callback(bin, tick_id);
                g_object_unref(bin);
            }
            tick_id = 0;
        }
        last_tick_us = 0;
    }

    void apply_offset(double y)
    {
        overscroll_y = y;
        if (OrionTabsTransformBin* bin = ORION_TABS_TRANSFORM_BIN(g_weak_ref_get(&bin_weak))) {
            orion_tabs_transform_bin_set_offset(
                bin, orion_tabs_transform_bin_get_offset_x(bin), static_cast<float>(y));
            g_object_unref(bin);
        }
    }

    void stop_all(bool reset_visual)
    {
        clear_debounce_timer();
        stop_spring_tick();
        raw_y = 0.0;
        locked_horizontal = false;
        gesture_axis_decided = false;
        spring.snap(0.0f);
        if (reset_visual) {
            apply_offset(0.0);
        } else {
            overscroll_y = 0.0;
        }
    }

    void arm_debounce(guint delay_ms)
    {
        clear_debounce_timer();
        debounce_timer_id = g_timeout_add(delay_ms, on_debounce_timeout, this);
    }

    void start_spring_back()
    {
        clear_debounce_timer();
        raw_y = 0.0;
        locked_horizontal = false;
        gesture_axis_decided = false;

        if (std::fabs(overscroll_y) < 0.15) {
            stop_spring_tick();
            spring.snap(0.0f);
            apply_offset(0.0);
            return;
        }

        stop_spring_tick();
        spring.snap(static_cast<float>(overscroll_y));
        spring.set_target(0.0f, kVerticalOverscrollSpringConfig);
        last_tick_us = 0;

        if (GtkWidget* bin = GTK_WIDGET(g_weak_ref_get(&bin_weak))) {
            tick_id = gtk_widget_add_tick_callback(bin, on_spring_tick, this, nullptr);
            g_object_unref(bin);
        } else {
            spring.snap(0.0f);
            overscroll_y = 0.0;
        }
    }

    static gboolean on_debounce_timeout(gpointer user_data)
    {
        auto* self = static_cast<VerticalTabsOverscrollState*>(user_data);
        self->debounce_timer_id = 0;
        self->start_spring_back();
        return G_SOURCE_REMOVE;
    }

    static gboolean on_spring_tick(GtkWidget* /*widget*/, GdkFrameClock* frame_clock, gpointer user_data)
    {
        auto* self = static_cast<VerticalTabsOverscrollState*>(user_data);
        const gint64 now_us = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
        if (self->last_tick_us == 0) {
            self->last_tick_us = now_us;
            return G_SOURCE_CONTINUE;
        }

        const float dt = std::clamp(
            static_cast<float>(now_us - self->last_tick_us) / 1e6f, 0.0005f, 0.05f);
        self->last_tick_us = now_us;

        self->spring.step(dt);
        if (self->spring.is_settled(0.15f, 0.5f)) {
            self->spring.snap(0.0f);
            self->apply_offset(0.0);
            self->tick_id = 0;
            self->last_tick_us = 0;
            return G_SOURCE_REMOVE;
        }

        self->apply_offset(static_cast<double>(self->spring.value));
        return G_SOURCE_CONTINUE;
    }

    static void on_scroll_begin(GtkEventControllerScroll* ctrl, gpointer user_data)
    {
        auto* self = static_cast<VerticalTabsOverscrollState*>(user_data);
        GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
        if (ev && gdk_event_get_event_type(ev) == GDK_SCROLL) {
            const GdkModifierType mods = gdk_event_get_modifier_state(ev);
            if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) {
                return;
            }
        }
        self->clear_debounce_timer();
        self->locked_horizontal = false;
        self->gesture_axis_decided = false;
        if (self->tick_id != 0 && std::fabs(self->overscroll_y) > 0.15) {
            self->stop_spring_tick();
            self->raw_y = inverse_rubberband(self->overscroll_y, kVerticalOverscrollMaxPullPx);
            self->gesture_axis_decided = true;
        }
    }

    static gboolean on_scroll(GtkEventControllerScroll* ctrl, gdouble dx, gdouble dy, gpointer user_data)
    {
        auto* self = static_cast<VerticalTabsOverscrollState*>(user_data);
        GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
        bool is_wheel = false;
        if (ev && gdk_event_get_event_type(ev) == GDK_SCROLL) {
            const GdkModifierType mods = gdk_event_get_modifier_state(ev);
            if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) {
                return FALSE;
            }
            if (gdk_scroll_event_is_stop(ev)) {
                const bool was_active = (std::fabs(self->raw_y) > 0.01 || std::fabs(self->overscroll_y) > 0.15);
                self->start_spring_back();
                return was_active ? TRUE : FALSE;
            }
            is_wheel = (gdk_scroll_event_get_unit(ev) == GDK_SCROLL_UNIT_WHEEL) ||
                       (gdk_scroll_event_get_direction(ev) != GDK_SCROLL_SMOOTH);
        }

        if (is_wheel) {
            self->locked_horizontal = false;
            self->gesture_axis_decided = false;
            if (std::fabs(dx) > std::fabs(dy) * 0.85 && std::fabs(dx) > 0.5) {
                return FALSE;
            }
        } else if (std::fabs(self->raw_y) < 0.01) {
            if (!self->gesture_axis_decided) {
                if (std::fabs(dx) > std::fabs(dy) * 0.85 && std::fabs(dx) > 0.5) {
                    self->locked_horizontal = true;
                    self->gesture_axis_decided = true;
                    return FALSE;
                }
                if (std::fabs(dy) > 0.5) {
                    self->gesture_axis_decided = true;
                }
            }
            if (self->locked_horizontal) {
                return FALSE;
            }
        }

        if (std::fabs(dy) < 1e-4) {
            return FALSE;
        }

        GtkScrolledWindow* sw = GTK_SCROLLED_WINDOW(g_weak_ref_get(&self->scrolled_weak));
        if (!sw) return FALSE;
        defer([sw]{ g_object_unref(sw); });

        GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(sw);
        if (!vadj) return FALSE;

        const double lower = gtk_adjustment_get_lower(vadj);
        const double upper = gtk_adjustment_get_upper(vadj);
        const double page_size = gtk_adjustment_get_page_size(vadj);
        const double value = gtk_adjustment_get_value(vadj);
        const double max_val = std::max(lower, upper - page_size);
        const bool at_top = (value <= lower + 0.5);
        const bool at_bottom = (value >= max_val - 0.5);

        const double delta_y = is_wheel ? (dy * kVerticalOverscrollWheelStepPx) : dy;

        // If catching an active spring-back mid-flight without an intervening scroll-begin,
        // seamlessly recover raw_y from current overscroll_y so there is zero visual snap.
        if (std::fabs(self->raw_y) < 0.01 && self->tick_id != 0 && std::fabs(self->overscroll_y) > 0.15) {
            self->stop_spring_tick();
            self->raw_y = inverse_rubberband(self->overscroll_y, kVerticalOverscrollMaxPullPx);
            self->gesture_axis_decided = true;
        }

        if (std::fabs(self->raw_y) > 0.01) {
            const double next_raw = self->raw_y - delta_y;
            if ((self->raw_y > 0.0 && next_raw <= 0.0) || (self->raw_y < 0.0 && next_raw >= 0.0)) {
                self->clear_debounce_timer();
                self->raw_y = 0.0;
                self->apply_offset(0.0);
                return TRUE;
            }
            self->raw_y = next_raw;
            self->apply_offset(damped_rubberband(self->raw_y, kVerticalOverscrollMaxPullPx));
            self->arm_debounce(is_wheel ? kVerticalOverscrollWheelDebounceMs : kVerticalOverscrollTouchpadSafetyMs);
            return TRUE;
        }

        if ((at_top && delta_y < 0.0) || (at_bottom && delta_y > 0.0)) {
            self->stop_spring_tick();
            self->raw_y = -delta_y;
            self->apply_offset(damped_rubberband(self->raw_y, kVerticalOverscrollMaxPullPx));
            self->arm_debounce(is_wheel ? kVerticalOverscrollWheelDebounceMs : kVerticalOverscrollTouchpadSafetyMs);
            return TRUE;
        }

        return FALSE;
    }

    static void on_scroll_end(GtkEventControllerScroll* /*ctrl*/, gpointer user_data)
    {
        auto* self = static_cast<VerticalTabsOverscrollState*>(user_data);
        self->start_spring_back();
    }

    static void on_unmap(GtkWidget* /*widget*/, gpointer user_data)
    {
        auto* self = static_cast<VerticalTabsOverscrollState*>(user_data);
        self->stop_all(true);
    }
};

// ============================================================================
// Live 3-Finger Vertical Tab-Switch Morphing Pill Indicator
// ============================================================================

constexpr const char* kTabMorphStateKey = "orion-sidebar-tab-morph-state";

struct SidebarTabMorphState {
    GWeakRef sidebar_weak;
    GWeakRef overlay_weak;
    GWeakRef indicator_weak;
    GWeakRef last_active_page_weak;
    GdkRectangle rect{0, 0, 0, 0};
    graphene_rect_t current_rect{};
    graphene_rect_t anim_from_rect{};
    graphene_rect_t anim_to_rect{};
    bool has_current_rect = false;
    bool active = false;
    bool swipe_driving = false;
    AdwAnimation* switch_anim = nullptr;
    guint settle_idle_id = 0;

    SidebarTabMorphState(Sidebar* sidebar, GtkOverlay* overlay, GtkWidget* indicator)
    {
        g_weak_ref_init(&sidebar_weak, sidebar);
        g_weak_ref_init(&overlay_weak, overlay);
        g_weak_ref_init(&indicator_weak, indicator);
        g_weak_ref_init(&last_active_page_weak, nullptr);
    }

    void stop_switch_anim(bool keep_visual = false)
    {
        if (settle_idle_id != 0) {
            g_source_remove(settle_idle_id);
            settle_idle_id = 0;
        }
        if (switch_anim) {
            g_signal_handlers_disconnect_by_data(switch_anim, this);
            adw_animation_pause(switch_anim);
            g_clear_object(&switch_anim);
        }
        if (!keep_visual) {
            active = false;
            if (GtkWidget* indicator = GTK_WIDGET(g_weak_ref_get(&indicator_weak))) {
                gtk_widget_set_opacity(indicator, 0.0);
                gtk_widget_set_visible(indicator, FALSE);
                g_object_unref(indicator);
            }
            if (GtkOverlay* overlay = GTK_OVERLAY(g_weak_ref_get(&overlay_weak))) {
                gtk_widget_remove_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
                g_object_unref(overlay);
            }
        }
    }

    ~SidebarTabMorphState()
    {
        stop_switch_anim(false);
        g_weak_ref_clear(&sidebar_weak);
        g_weak_ref_clear(&overlay_weak);
        g_weak_ref_clear(&indicator_weak);
        g_weak_ref_clear(&last_active_page_weak);
    }
};

static void
on_sidebar_switch_anim_value(double value, gpointer user_data)
{
    auto* state = static_cast<SidebarTabMorphState*>(user_data);
    GtkOverlay* overlay = GTK_OVERLAY(g_weak_ref_get(&state->overlay_weak));
    GtkWidget* indicator = GTK_WIDGET(g_weak_ref_get(&state->indicator_weak));
    if (!overlay || !indicator) {
        if (overlay) g_object_unref(overlay);
        if (indicator) g_object_unref(indicator);
        return;
    }
    defer([overlay, indicator]{
        g_object_unref(overlay);
        g_object_unref(indicator);
    });

    const double t = std::clamp(value, 0.0, 1.0);
    const double cur_x = static_cast<double>(state->anim_from_rect.origin.x) +
                         static_cast<double>(state->anim_to_rect.origin.x - state->anim_from_rect.origin.x) * t;
    const double cur_y = static_cast<double>(state->anim_from_rect.origin.y) +
                         static_cast<double>(state->anim_to_rect.origin.y - state->anim_from_rect.origin.y) * t;
    const double cur_w = static_cast<double>(state->anim_from_rect.size.width) +
                         static_cast<double>(state->anim_to_rect.size.width - state->anim_from_rect.size.width) * t;
    const double cur_h = static_cast<double>(state->anim_from_rect.size.height) +
                         static_cast<double>(state->anim_to_rect.size.height - state->anim_from_rect.size.height) * t;

    state->rect.x = static_cast<int>(std::lround(cur_x));
    state->rect.y = static_cast<int>(std::lround(cur_y));
    state->rect.width = std::max(1, static_cast<int>(std::lround(cur_w)));
    state->rect.height = std::max(1, static_cast<int>(std::lround(cur_h)));
    state->current_rect = GRAPHENE_RECT_INIT(
        static_cast<float>(cur_x),
        static_cast<float>(cur_y),
        static_cast<float>(cur_w),
        static_cast<float>(cur_h));
    state->has_current_rect = true;
    state->active = true;

    gtk_widget_set_opacity(indicator, 1.0);
    if (!gtk_widget_get_visible(indicator)) {
        gtk_widget_set_visible(indicator, TRUE);
    }
    gtk_widget_queue_allocate(GTK_WIDGET(overlay));
}

static void
on_sidebar_switch_anim_done(AdwAnimation* anim, gpointer user_data)
{
    auto* state = static_cast<SidebarTabMorphState*>(user_data);
    if (state->switch_anim == anim) {
        g_clear_object(&state->switch_anim);
    }
    state->current_rect = state->anim_to_rect;
    state->has_current_rect = true;
    state->active = false;

    if (GtkWidget* indicator = GTK_WIDGET(g_weak_ref_get(&state->indicator_weak))) {
        gtk_widget_set_opacity(indicator, 0.0);
        gtk_widget_set_visible(indicator, FALSE);
        g_object_unref(indicator);
    }
    if (GtkOverlay* overlay = GTK_OVERLAY(g_weak_ref_get(&state->overlay_weak))) {
        gtk_widget_remove_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
        g_object_unref(overlay);
    }
}

gboolean
on_tabs_morph_overlay_get_child_position(
    GtkOverlay* /*overlay*/, GtkWidget* widget, GdkRectangle* allocation, gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    auto* state = static_cast<SidebarTabMorphState*>(
        g_object_get_data(G_OBJECT(sidebar), kTabMorphStateKey));
    if (!state || !state->active) return FALSE;

    GtkWidget* indicator = GTK_WIDGET(g_weak_ref_get(&state->indicator_weak));
    if (!indicator) return FALSE;
    defer([indicator]{ g_object_unref(indicator); });

    if (widget != indicator) return FALSE;

    *allocation = state->rect;
    return TRUE;
}

GtkWidget*
find_tab_row_in_container(GtkWidget* container, AdwTabPage* page)
{
    if (!container || !page) return nullptr;
    for (GtkWidget* item_w = gtk_widget_get_first_child(container);
         item_w != nullptr;
         item_w = gtk_widget_get_next_sibling(item_w))
    {
        if (!gtk_widget_get_visible(item_w)) continue;
        GtkWidget* child = gtk_widget_get_first_child(item_w);
        if (child && ORION_IS_TAB_ANIM_BOX(child) &&
            orion_tab_anim_box_get_page(ORION_TAB_ANIM_BOX(child)) == page)
        {
            // Return the GtkListItemWidget/row itself so bounds match `row:selected` pixel-for-pixel.
            return item_w;
        }
    }
    return nullptr;
}

GtkWidget*
find_sidebar_tab_row_for_page(Sidebar* sidebar, AdwTabPage* page)
{
    if (!sidebar || !page) return nullptr;
    if (adw_tab_page_get_pinned(page)) {
        if (GtkWidget* found = find_tab_row_in_container(
                GTK_WIDGET(sidebar_get_pinned_tabs_grid_view(sidebar)), page)) {
            return found;
        }
    }
    if (GtkWidget* found = find_tab_row_in_container(
            GTK_WIDGET(sidebar_get_tabs_list_view(sidebar)), page)) {
        return found;
    }
    return find_tab_row_in_container(
        GTK_WIDGET(sidebar_get_pinned_tabs_grid_view(sidebar)), page);
}

static bool
rect_is_visible_in_overlay(const graphene_rect_t& r, GtkWidget* overlay)
{
    const float ow = static_cast<float>(gtk_widget_get_width(overlay));
    const float oh = static_cast<float>(gtk_widget_get_height(overlay));
    if (ow <= 0.0f || oh <= 0.0f || r.size.width < 16.0f || r.size.height < 16.0f) {
        return false;
    }
    return (r.origin.y + r.size.height) > 0.0f && r.origin.y < oh &&
           (r.origin.x + r.size.width) > 0.0f && r.origin.x < ow;
}

static gboolean
on_sidebar_animate_selection_idle(gpointer user_data)
{
    auto* state = static_cast<SidebarTabMorphState*>(user_data);
    state->settle_idle_id = 0;
    if (state->swipe_driving) return G_SOURCE_REMOVE;

    Sidebar* sidebar = APP_SIDEBAR(g_weak_ref_get(&state->sidebar_weak));
    GtkOverlay* overlay = GTK_OVERLAY(g_weak_ref_get(&state->overlay_weak));
    GtkWidget* indicator = GTK_WIDGET(g_weak_ref_get(&state->indicator_weak));
    if (!sidebar || !overlay || !indicator) {
        if (sidebar) g_object_unref(sidebar);
        if (overlay) g_object_unref(overlay);
        if (indicator) g_object_unref(indicator);
        return G_SOURCE_REMOVE;
    }
    defer([sidebar, overlay, indicator]{
        g_object_unref(sidebar);
        g_object_unref(overlay);
        g_object_unref(indicator);
    });

    if (!gtk_widget_get_mapped(GTK_WIDGET(overlay))) {
        state->stop_switch_anim(false);
        return G_SOURCE_REMOVE;
    }

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    OrionWebviewTabView* otv = win ? main_window_get_webview_tab_view(win) : nullptr;
    AdwTabView* adw_tv = otv ? orion_webview_tab_view_get_actual_view(otv) : nullptr;
    AdwTabPage* active_page = adw_tv ? adw_tab_view_get_selected_page(adw_tv) : nullptr;
    if (!active_page) {
        state->stop_switch_anim(false);
        return G_SOURCE_REMOVE;
    }

    AdwTabPage* prev_page = ADW_TAB_PAGE(g_weak_ref_get(&state->last_active_page_weak));
    defer([prev_page]{ if (prev_page) g_object_unref(prev_page); });

    GtkWidget* active_row = find_sidebar_tab_row_for_page(sidebar, active_page);
    graphene_rect_t dst_rect{};
    if (!active_row || !gtk_widget_compute_bounds(active_row, GTK_WIDGET(overlay), &dst_rect) ||
        !rect_is_visible_in_overlay(dst_rect, GTK_WIDGET(overlay)))
    {
        g_weak_ref_set(&state->last_active_page_weak, active_page);
        state->stop_switch_anim(false);
        return G_SOURCE_REMOVE;
    }

    // Update remembered active page before checking whether to animate.
    g_weak_ref_set(&state->last_active_page_weak, active_page);

    if (!adw_get_enable_animations(GTK_WIDGET(overlay)) || !prev_page || prev_page == active_page) {
        state->current_rect = dst_rect;
        state->has_current_rect = true;
        state->stop_switch_anim(false);
        return G_SOURCE_REMOVE;
    }

    // Compute fresh source rect: if already mid-flight, seamlessly continue from the live
    // interpolated rect; otherwise measure the previous tab's exact current row bounds so
    // scrolling, resizing, or inserting/closing tabs can never produce a stale teleport.
    graphene_rect_t src_rect{};
    bool has_src = false;
    if (state->switch_anim && state->has_current_rect) {
        src_rect = state->current_rect;
        has_src = rect_is_visible_in_overlay(src_rect, GTK_WIDGET(overlay));
    } else if (GtkWidget* prev_row = find_sidebar_tab_row_for_page(sidebar, prev_page)) {
        if (gtk_widget_compute_bounds(prev_row, GTK_WIDGET(overlay), &src_rect)) {
            has_src = rect_is_visible_in_overlay(src_rect, GTK_WIDGET(overlay));
        }
    }

    if (!has_src) {
        state->current_rect = dst_rect;
        state->has_current_rect = true;
        state->stop_switch_anim(false);
        return G_SOURCE_REMOVE;
    }

    const float dy = std::fabs(dst_rect.origin.y - src_rect.origin.y);
    const float dx = std::fabs(dst_rect.origin.x - src_rect.origin.x);
    if (dy < 2.0f && dx < 2.0f) {
        state->current_rect = dst_rect;
        state->has_current_rect = true;
        state->stop_switch_anim(false);
        return G_SOURCE_REMOVE;
    }

    state->stop_switch_anim(/*keep_visual=*/true);
    state->anim_from_rect = src_rect;
    state->anim_to_rect = dst_rect;
    gtk_widget_add_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
    on_sidebar_switch_anim_value(0.0, state);

    AdwAnimationTarget* target = adw_callback_animation_target_new(on_sidebar_switch_anim_value, state, nullptr);
    AdwSpringParams* spring = adw_spring_params_new(/*damping_ratio=*/1.0, /*mass=*/1.0, /*stiffness=*/560.0);
    AdwAnimation* anim = adw_spring_animation_new(GTK_WIDGET(overlay), 0.0, 1.0, spring, target);
    adw_spring_params_unref(spring);
    adw_spring_animation_set_clamp(ADW_SPRING_ANIMATION(anim), TRUE);
    g_signal_connect(anim, "done", G_CALLBACK(on_sidebar_switch_anim_done), state);
    state->switch_anim = anim;
    adw_animation_play(anim);
    return G_SOURCE_REMOVE;
}

} // namespace

void
sidebar_tabs_list_view_attach_overscroll(
    Sidebar* /*self*/, GtkScrolledWindow* scrolled_window, OrionTabsTransformBin* transform_bin)
{
    g_return_if_fail(GTK_IS_SCROLLED_WINDOW(scrolled_window));
    g_return_if_fail(ORION_IS_TABS_TRANSFORM_BIN(transform_bin));

    auto* state = new VerticalTabsOverscrollState(scrolled_window, transform_bin);
    g_object_set_data_full(
        G_OBJECT(scrolled_window),
        kVerticalOverscrollStateKey,
        state,
        [](gpointer data) { delete static_cast<VerticalTabsOverscrollState*>(data); });

    GtkEventController* scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
    gtk_event_controller_set_propagation_phase(scroll, GTK_PHASE_CAPTURE);
    g_signal_connect(scroll, "scroll-begin", G_CALLBACK(VerticalTabsOverscrollState::on_scroll_begin), state);
    g_signal_connect(scroll, "scroll", G_CALLBACK(VerticalTabsOverscrollState::on_scroll), state);
    g_signal_connect(scroll, "scroll-end", G_CALLBACK(VerticalTabsOverscrollState::on_scroll_end), state);
    gtk_widget_add_controller(GTK_WIDGET(scrolled_window), scroll);

    g_signal_connect(scrolled_window, "unmap", G_CALLBACK(VerticalTabsOverscrollState::on_unmap), state);
}

void
sidebar_current_window_tabs_view_setup_morph_indicator(
    Sidebar* self, GtkOverlay* overlay, GtkWidget* indicator)
{
    g_return_if_fail(APP_IS_SIDEBAR(self));
    g_return_if_fail(GTK_IS_OVERLAY(overlay));
    g_return_if_fail(GTK_IS_WIDGET(indicator));

    auto* state = new SidebarTabMorphState(self, overlay, indicator);
    g_object_set_data_full(
        G_OBJECT(self),
        kTabMorphStateKey,
        state,
        [](gpointer data) { delete static_cast<SidebarTabMorphState*>(data); });

    gtk_widget_set_overflow(GTK_WIDGET(overlay), GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_can_target(indicator, FALSE);
    gtk_widget_set_visible(indicator, FALSE);
    g_signal_connect(overlay, "get-child-position", G_CALLBACK(on_tabs_morph_overlay_get_child_position), self);
}

void
sidebar_current_window_tabs_view_animate_selection(Sidebar* self)
{
    if (!self || !APP_IS_SIDEBAR(self)) return;
    auto* state = static_cast<SidebarTabMorphState*>(
        g_object_get_data(G_OBJECT(self), kTabMorphStateKey));
    if (!state || state->swipe_driving) return;

    if (state->settle_idle_id != 0) {
        g_source_remove(state->settle_idle_id);
        state->settle_idle_id = 0;
    }
    state->settle_idle_id = g_idle_add(on_sidebar_animate_selection_idle, state);
}

void
sidebar_current_window_tabs_view_set_swipe_progress(Sidebar* self, double progress)
{
    if (!self || !APP_IS_SIDEBAR(self)) return;

    auto* state = static_cast<SidebarTabMorphState*>(
        g_object_get_data(G_OBJECT(self), kTabMorphStateKey));
    if (!state) return;

    GtkOverlay* overlay = GTK_OVERLAY(g_weak_ref_get(&state->overlay_weak));
    GtkWidget* indicator = GTK_WIDGET(g_weak_ref_get(&state->indicator_weak));
    if (!overlay || !indicator) {
        if (overlay) g_object_unref(overlay);
        if (indicator) g_object_unref(indicator);
        return;
    }
    defer([overlay, indicator]{
        g_object_unref(overlay);
        g_object_unref(indicator);
    });

    if (std::fabs(progress) < 0.002 || !gtk_widget_get_mapped(GTK_WIDGET(overlay))) {
        state->swipe_driving = false;
        if (!state->switch_anim) {
            state->active = false;
            gtk_widget_remove_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
            if (gtk_widget_get_visible(indicator)) {
                gtk_widget_set_opacity(indicator, 0.0);
                gtk_widget_set_visible(indicator, FALSE);
            }
        }
        return;
    }

    state->stop_switch_anim(/*keep_visual=*/true);
    state->swipe_driving = true;

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    OrionWebviewTabView* otv = win ? main_window_get_webview_tab_view(win) : nullptr;
    AdwTabView* adw_tv = otv ? orion_webview_tab_view_get_actual_view(otv) : nullptr;
    AdwTabPage* active_page = adw_tv ? adw_tab_view_get_selected_page(adw_tv) : nullptr;
    if (!active_page) {
        state->active = false;
        gtk_widget_remove_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
        gtk_widget_set_visible(indicator, FALSE);
        return;
    }
    g_weak_ref_set(&state->last_active_page_weak, active_page);

    GtkWidget* active_row = find_sidebar_tab_row_for_page(self, active_page);
    graphene_rect_t src_rect{};
    if (!active_row || !gtk_widget_compute_bounds(active_row, GTK_WIDGET(overlay), &src_rect) ||
        src_rect.size.width < 1.0f || src_rect.size.height < 1.0f)
    {
        state->active = false;
        gtk_widget_remove_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
        gtk_widget_set_visible(indicator, FALSE);
        return;
    }

    const int n_pages = adw_tab_view_get_n_pages(adw_tv);
    const int active_pos = adw_tab_view_get_page_position(adw_tv, active_page);
    const int dir = (progress > 0.0) ? 1 : -1;
    const int target_pos = active_pos + dir;
    AdwTabPage* target_page = (target_pos >= 0 && target_pos < n_pages)
        ? adw_tab_view_get_nth_page(adw_tv, target_pos)
        : nullptr;

    graphene_rect_t dst_rect = src_rect;
    GtkWidget* target_row = target_page ? find_sidebar_tab_row_for_page(self, target_page) : nullptr;
    if (!target_row || !gtk_widget_compute_bounds(target_row, GTK_WIDGET(overlay), &dst_rect) ||
        dst_rect.size.width < 1.0f || dst_rect.size.height < 1.0f)
    {
        dst_rect = src_rect;
        dst_rect.origin.y += static_cast<float>(dir) * (src_rect.size.height + 2.0f);
    }

    const double t = std::clamp(std::fabs(progress), 0.0, 1.0);
    const double cur_x = static_cast<double>(src_rect.origin.x) +
                         static_cast<double>(dst_rect.origin.x - src_rect.origin.x) * t;
    const double cur_y = static_cast<double>(src_rect.origin.y) +
                         static_cast<double>(dst_rect.origin.y - src_rect.origin.y) * t;
    const double cur_w = static_cast<double>(src_rect.size.width) +
                         static_cast<double>(dst_rect.size.width - src_rect.size.width) * t;
    const double cur_h = static_cast<double>(src_rect.size.height) +
                         static_cast<double>(dst_rect.size.height - src_rect.size.height) * t;

    state->rect.x = static_cast<int>(std::lround(cur_x));
    state->rect.y = static_cast<int>(std::lround(cur_y));
    state->rect.width = std::max(1, static_cast<int>(std::lround(cur_w)));
    state->rect.height = std::max(1, static_cast<int>(std::lround(cur_h)));
    state->current_rect = GRAPHENE_RECT_INIT(
        static_cast<float>(cur_x),
        static_cast<float>(cur_y),
        static_cast<float>(cur_w),
        static_cast<float>(cur_h));
    state->has_current_rect = true;
    state->active = true;

    gtk_widget_add_css_class(GTK_WIDGET(overlay), "orion-sidebar-tab-switching");
    gtk_widget_set_opacity(indicator, 1.0);
    if (!gtk_widget_get_visible(indicator)) {
        gtk_widget_set_visible(indicator, TRUE);
    }
    gtk_widget_queue_allocate(GTK_WIDGET(overlay));
}
