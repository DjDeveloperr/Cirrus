#define ENABLE_VERBOSE_LOGS 0
#define ENABLE_TAB_DEBUG_INFO !NDEBUG && 0

#include <algorithm>
#include <cmath>
#include <string>

#include <common/src/defer.h>
#include <core/settings.h>

#include "tab_bar.h"
#include "window/columnview/orion_filter_selection_model.h"
#include "window/main_window/main_window.h"
#include "window/main_window/tab_anim_box.h"
#include "util/dialog_util.h"
#include "util/image_util.h"
#include "util/tab_context_menu.h"
#include "window/main_window/sidebar/sidebar_current_window_tabs_view.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/orion_webview_tabview_widgets/orion_address_entry.h"

#include "window/scaled_container/forced_size_container.h"

#define NORMAL_TAB_MAX_WIDTH 232
#define NORMAL_TAB_MIN_WIDTH 104
#define COMPACT_TAB_MAX_WIDTH 280
#define COMPACT_TAB_MIN_WIDTH 36
#define COMPACT_TITLE_THRESHOLD 72
#define COMPACT_PILL_HEIGHT 34
#define MIN_TITLE_WIDTH 72
#define MIN_FAVICON_SIZE 16

struct _TabBar
{
    GtkBox parent_type;

    GtkListView* pinned_view;
    GtkWidget* pinned_sep;
    GtkListView* unpinned_view;
    GtkScrolledWindow* unpinned_tabs_scrolled_window;

    GtkScrolledWindow* compact_scrolled_window;
    GtkBox* compact_strip_box;
    GtkOverlay* compact_active_slot;
    GtkWidget* compact_active_close_btn;
    GtkWidget* compact_address_widget;
    AdwTabPage* compact_last_selected_page;
    gulong compact_pages_changed_id;
    gulong compact_selected_page_id;
    int prev_compact_strip_width;
    int compact_inactive_width;
    int compact_active_width;
    bool compact_show_titles;
    guint compact_scroll_idle_id;

    // Smooth selected-tab highlight glide animation (Normal & Compact modes)
    AdwAnimation* switch_pill_anim;
    double switch_pill_progress;
    graphene_rect_t switch_from_rect;
    graphene_rect_t last_selected_rect;
    bool has_last_selected_rect;
    bool switch_pill_active;
    bool compact_switch_pending;
    graphene_rect_t compact_from_rect;
    graphene_rect_t compact_last_rect;
    bool has_compact_last_rect;

    OrionWebviewTabView* tab_view;
    int prev_unpinned_tab_list_width;
    int tab_width;
    int target_tab_width;
    AdwAnimation* tab_width_anim;
    GBinding* show_favicons_setting_binding;
    GBinding* show_titles_setting_binding;
    bool show_favicons_inside_tabs;
    bool always_show_titles_setting;
    bool show_titles;
    double swipe_progress;
};

enum {
    PROP_0,
    PROP_TAB_VIEW,
    PROP_TAB_WIDTH,
    PROP_SHOW_FAVICONS,
    PROP_ALWAYS_SHOW_TITLES_SETTING,
    PROP_SHOW_TITLES,
    N_PROPS,
};

static GParamSpec* obj_properties[N_PROPS] = {NULL, };

G_DEFINE_TYPE(TabBar, tab_bar, GTK_TYPE_BOX)


static void tab_bar_update_tab_width(TabBar* tab_bar, bool animate = false);
static void tab_bar_rebuild_compact_strip(TabBar* self);
static void tab_bar_update_compact_widths(TabBar* self);
static void tab_bar_disconnect_compact_signals(TabBar* self);
static void tab_bar_connect_compact_signals(TabBar* self);
static void tab_bar_start_switch_pill_anim(TabBar* self, const graphene_rect_t& from_rect);
static void tab_bar_stop_switch_pill_anim(TabBar* self);

static void
on_filter_item_notify_pinned(AdwTabPage* page, GParamSpec* pspec, gpointer user_data)
{
    GtkFilter* filter = GTK_FILTER(user_data);
    gtk_filter_changed(filter, GTK_FILTER_CHANGE_DIFFERENT);
}

static gboolean
pinned_filter_func(gpointer item, gpointer user_data)
{
    g_signal_handlers_disconnect_by_data(item, user_data);
    g_signal_connect_object(item, "notify::pinned", G_CALLBACK(on_filter_item_notify_pinned), user_data, G_CONNECT_DEFAULT);
    return adw_tab_page_get_pinned(ADW_TAB_PAGE(item));
}

static gboolean
unpinned_filter_func(gpointer item, gpointer user_data)
{
    g_signal_handlers_disconnect_by_data(item, user_data);
    g_signal_connect_object(item, "notify::pinned", G_CALLBACK(on_filter_item_notify_pinned), user_data, G_CONNECT_DEFAULT);
    return !adw_tab_page_get_pinned(ADW_TAB_PAGE(item));
}

static void
on_tab_bar_tab_model_items_changed(TabBar* self)
{
    orion::log_verbose("on_tab_bar_tab_model_items_changed");
    if (!(self->tab_view)) {
        // tab bar was probably disposed already
        return;
    }
    tab_bar_update_tab_width(self, true);
}

static void
tab_bar_scroll_to_selection(TabBar* tab_bar)
{
    GtkSelectionModel* model = gtk_list_view_get_model(tab_bar->unpinned_view);
    if(!model) return;
    GtkBitset* selection = gtk_selection_model_get_selection(model);
    defer([selection]{ gtk_bitset_unref(selection); });
    if(gtk_bitset_get_size(selection))
    {
        uint n_items = g_list_model_get_n_items(G_LIST_MODEL(model));
        //orion::log_debug("items selected: %llu, first selected item: %llu, model length: %u", gtk_bitset_get_size(selection), gtk_bitset_get_nth(selection, 0), n_items);
        
        
        if(gtk_bitset_get_nth(selection, 0)<n_items)
        {
            //scroll is done inside of an idle callback as listview might not have the list item constructed at this point
            orion::gtk::WeakRefWrapper* view_weak_ref_ptr = new orion::gtk::WeakRefWrapper(tab_bar->unpinned_view);
            auto scroll_to_idle_cb = [](gpointer data){
                orion::gtk::WeakRefWrapper* view_weak_ref_ptr = static_cast<orion::gtk::WeakRefWrapper*>(data);
                orion::gtk::GObjectPtr view_strong_ref = view_weak_ref_ptr->lock();
                if(!view_strong_ref) return G_SOURCE_REMOVE;

                GtkListView* view = GTK_LIST_VIEW(view_strong_ref.get());


                GtkBitset* selection = gtk_selection_model_get_selection(gtk_list_view_get_model(view));
                defer([selection]{ gtk_bitset_unref(selection); });
                if(gtk_bitset_get_size(selection))
                {
                    gtk_list_view_scroll_to(view, gtk_bitset_get_nth(selection, 0), GTK_LIST_SCROLL_FOCUS, NULL);
                }
                return G_SOURCE_REMOVE;
            };
            auto user_data_destroy = [](gpointer data){
                delete static_cast<orion::gtk::WeakRefWrapper*>(data);
            };
            g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, scroll_to_idle_cb, view_weak_ref_ptr, user_data_destroy);
            //gtk_list_view_scroll_to(tab_bar->unpinned_view, gtk_bitset_get_nth(selection, 0), GTK_LIST_SCROLL_FOCUS, NULL);
        }
        else
        {
            orion::log_debug("on_tab_bar_unpinned_tab_model_selection_changed(): gtk_bitset_get_nth(selection, 0) < n_items failed");
            orion::log_debug("this likely means something is wrong with OrionTabSelectionModel's implementation of items_changed, selection_changed handling");
        }
    }
    else if(g_list_model_get_n_items(G_LIST_MODEL(model)))
    {
        gtk_list_view_scroll_to(tab_bar->unpinned_view, 0, GTK_LIST_SCROLL_NONE, NULL);
    }
}

static void
on_tab_bar_unpinned_tab_model_selection_changed(GtkSelectionModel* self, guint pos, guint n_items, TabBar* tab_bar)
{
    // Trigger smooth highlight glide from previous selected tab rect to newly selected tab
    if (!tab_bar->compact_address_widget)
    {
        GtkBitset* selection = gtk_selection_model_get_selection(self);
        const bool has_unpinned_selection = selection && gtk_bitset_get_size(selection) > 0;
        if (selection) {
            gtk_bitset_unref(selection);
        }

        if (has_unpinned_selection)
        {
            if (tab_bar->has_last_selected_rect &&
                std::abs(tab_bar->swipe_progress) < 1e-4 &&
                gtk_widget_is_drawable(GTK_WIDGET(tab_bar)) &&
                adw_get_enable_animations(GTK_WIDGET(tab_bar)))
            {
                tab_bar_start_switch_pill_anim(tab_bar, tab_bar->last_selected_rect);
            }
        }
        else
        {
            tab_bar_stop_switch_pill_anim(tab_bar);
        }
    }
    //attempts to scroll to newly selected item, if there is one
    tab_bar_scroll_to_selection(tab_bar);
}

static void
tab_bar_unbind_tab_view(TabBar* self)
{
    if(self->tab_view)
    {
        tab_bar_disconnect_compact_signals(self);
        g_signal_handlers_disconnect_by_data(gtk_list_view_get_model(self->unpinned_view), self);
        g_signal_handlers_disconnect_by_data(gtk_list_view_get_model(self->pinned_view), self);
        self->tab_view = NULL;
    }
}

void
tab_bar_set_tab_view(TabBar* self, OrionWebviewTabView* tab_view)
{
    g_assert(APP_IS_TAB_BAR(self));
    if(self->tab_view != tab_view)
    {
        tab_bar_unbind_tab_view(self);
        //TODO: unbind old
        self->tab_view = tab_view;
        AdwTabView* view = orion_webview_tab_view_get_actual_view(tab_view);

        OrionFilterSelectionModel* pinned_model = orion_filter_selection_model_new(GTK_SELECTION_MODEL(adw_tab_view_get_pages(view)));
        GtkCustomFilter* pinned_filter = gtk_custom_filter_new(NULL, NULL, NULL);
        defer([pinned_filter]{ g_object_unref(pinned_filter); });
        gtk_custom_filter_set_filter_func(pinned_filter, pinned_filter_func, pinned_filter, NULL);
        orion_filter_selection_model_set_filter(pinned_model, GTK_FILTER(pinned_filter));
        gtk_list_view_set_model(self->pinned_view, GTK_SELECTION_MODEL(pinned_model));

        
        OrionFilterSelectionModel* unpinned_model = orion_filter_selection_model_new(GTK_SELECTION_MODEL(adw_tab_view_get_pages(view)));
        GtkCustomFilter* unpinned_filter = gtk_custom_filter_new(NULL, NULL, NULL);
        defer([unpinned_filter]{ g_object_unref(unpinned_filter); });
        gtk_custom_filter_set_filter_func(unpinned_filter, unpinned_filter_func, unpinned_filter, NULL);
        orion_filter_selection_model_set_filter(unpinned_model, GTK_FILTER(unpinned_filter));
        g_signal_connect_object(unpinned_model, "items-changed", G_CALLBACK(on_tab_bar_tab_model_items_changed), self, G_CONNECT_SWAPPED);
        g_signal_connect_data(unpinned_model, "selection-changed", G_CALLBACK(on_tab_bar_unpinned_tab_model_selection_changed), self, NULL, G_CONNECT_AFTER);
        g_signal_connect_object(pinned_model, "items-changed", G_CALLBACK(on_tab_bar_tab_model_items_changed), self, G_CONNECT_SWAPPED);
        gtk_list_view_set_model(self->unpinned_view, GTK_SELECTION_MODEL(unpinned_model));
        tab_bar_update_tab_width(self);

        if (self->compact_address_widget) {
            tab_bar_connect_compact_signals(self);
            tab_bar_rebuild_compact_strip(self);
        }

        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_TAB_VIEW]);
    }
}

OrionWebviewTabView*
tab_bar_get_tab_view(TabBar* self)
{
    return self->tab_view;
}

static void
on_tab_width_anim_value(double value, gpointer user_data)
{
    TabBar* tab_bar = APP_TAB_BAR(user_data);
    int w = std::max(1, static_cast<int>(std::lround(value)));
    if (tab_bar->tab_width != w) {
        tab_bar->tab_width = w;
        g_object_notify_by_pspec(G_OBJECT(tab_bar), obj_properties[PROP_TAB_WIDTH]);
    }
}

static void
on_tab_width_anim_done(AdwAnimation* anim, gpointer user_data)
{
    TabBar* tab_bar = APP_TAB_BAR(user_data);
    if (tab_bar->tab_width_anim == anim) {
        g_clear_object(&tab_bar->tab_width_anim);
    }
    if (tab_bar->tab_width != tab_bar->target_tab_width) {
        tab_bar->tab_width = tab_bar->target_tab_width;
        g_object_notify_by_pspec(G_OBJECT(tab_bar), obj_properties[PROP_TAB_WIDTH]);
    }
}

void
tab_bar_set_swipe_progress(TabBar* self, double progress)
{
    g_return_if_fail(APP_IS_TAB_BAR(self));
    const double clamped = std::clamp(progress, -1.0, 1.0);
    if (std::abs(self->swipe_progress - clamped) < 1e-4) {
        return;
    }
    self->swipe_progress = clamped;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
tab_bar_update_tab_width(TabBar* tab_bar, bool animate)
{
    GListModel* model = G_LIST_MODEL(gtk_list_view_get_model(tab_bar->unpinned_view));
    if(!model) return;
    const int px_width = gtk_widget_get_width(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window));
    const int n_pages = static_cast<int>(g_list_model_get_n_items(model));

    const bool is_compact = gtk_widget_has_css_class(GTK_WIDGET(tab_bar), "orion-compact-tab-bar");
    const int max_tab_width = is_compact ? COMPACT_TAB_MAX_WIDTH : NORMAL_TAB_MAX_WIDTH;
    const int min_tab_width = is_compact ? COMPACT_TAB_MIN_WIDTH : NORMAL_TAB_MIN_WIDTH;

    int result = max_tab_width;
    if (n_pages > 0 && px_width > 0) {
        // 0.985 margin avoids floating-point rounding triggering an unintended horizontal scrollbar
        const double available = static_cast<double>(px_width) * 0.985;
        const int per_tab = static_cast<int>(std::floor(available / static_cast<double>(n_pages)));
        result = std::clamp(per_tab, min_tab_width, max_tab_width);
    }

    const bool force_show_titles = tab_bar->always_show_titles_setting || (!tab_bar->show_favicons_inside_tabs);
    const bool actually_show_titles = force_show_titles || (result >= MIN_TITLE_WIDTH);

    if(tab_bar->show_titles != actually_show_titles)
    {
        tab_bar->show_titles = actually_show_titles;
        g_object_notify_by_pspec(G_OBJECT(tab_bar), obj_properties[PROP_SHOW_TITLES]);
    }

    tab_bar->target_tab_width = result;

    if (animate &&
        tab_bar->tab_width > 0 &&
        tab_bar->tab_width != result &&
        gtk_widget_is_drawable(GTK_WIDGET(tab_bar)) &&
        adw_get_enable_animations(GTK_WIDGET(tab_bar)))
    {
        if (tab_bar->tab_width_anim) {
            g_signal_handlers_disconnect_by_data(tab_bar->tab_width_anim, tab_bar);
            adw_animation_pause(tab_bar->tab_width_anim);
            g_clear_object(&tab_bar->tab_width_anim);
        }
        AdwAnimationTarget* target = adw_callback_animation_target_new(on_tab_width_anim_value, tab_bar, nullptr);
        AdwAnimation* anim = adw_timed_animation_new(
            GTK_WIDGET(tab_bar),
            static_cast<double>(tab_bar->tab_width),
            static_cast<double>(result),
            165,
            target);
        adw_timed_animation_set_easing(ADW_TIMED_ANIMATION(anim), ADW_EASE_OUT_CUBIC);
        g_signal_connect(anim, "done", G_CALLBACK(on_tab_width_anim_done), tab_bar);
        tab_bar->tab_width_anim = anim;
        adw_animation_play(anim);
        return;
    }

    if (tab_bar->tab_width_anim) {
        g_signal_handlers_disconnect_by_data(tab_bar->tab_width_anim, tab_bar);
        adw_animation_pause(tab_bar->tab_width_anim);
        g_clear_object(&tab_bar->tab_width_anim);
    }

    tab_bar->tab_width = result;
    g_object_notify_by_pspec(G_OBJECT(tab_bar), obj_properties[PROP_TAB_WIDTH]);
}

static void
tab_bar_set_property(GObject* object, guint property_id, const GValue* value, GParamSpec* pspec)
{
    TabBar *self = APP_TAB_BAR(object);

    switch (property_id) {
    case PROP_TAB_VIEW:
        tab_bar_set_tab_view(self, ORION_WEBVIEW_TAB_VIEW(g_value_get_object(value)));
        break;
    case PROP_SHOW_FAVICONS:
        self->show_favicons_inside_tabs = g_value_get_boolean(value);
        g_object_notify_by_pspec(object, obj_properties[PROP_SHOW_FAVICONS]);
        tab_bar_update_tab_width(self);
        break;
    case PROP_ALWAYS_SHOW_TITLES_SETTING:
        self->always_show_titles_setting = g_value_get_boolean(value);
        orion::log_verbose("%s", std::format("always shot titles setting new value: {}", self->always_show_titles_setting).c_str());
        g_object_notify_by_pspec(object, obj_properties[PROP_ALWAYS_SHOW_TITLES_SETTING]);
        tab_bar_update_tab_width(self);
        break;

    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
        break;
    }
}

static void
tab_bar_get_property(GObject* object, guint property_id, GValue* value, GParamSpec* pspec)
{
    TabBar *self = APP_TAB_BAR(object);

    switch (property_id) {
    case PROP_TAB_VIEW:
        g_value_set_object(value, tab_bar_get_tab_view(self));
        break;
    case PROP_TAB_WIDTH:
        g_value_set_int(value, self->tab_width);
        break;
    case PROP_SHOW_FAVICONS:
        g_value_set_boolean(value, self->show_favicons_inside_tabs);
        break;
    case PROP_ALWAYS_SHOW_TITLES_SETTING:
        g_value_set_boolean(value, self->always_show_titles_setting | (!self->show_favicons_inside_tabs));
        break;
    case PROP_SHOW_TITLES:
        orion::log_verbose("%s", std::format("show titles: {}", self->show_titles).c_str());
        g_value_set_boolean(value, self->show_titles);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
        break;
    }
}

static void
on_compact_active_close_clicked(GtkButton* /*btn*/, gpointer user_data)
{
    TabBar* self = APP_TAB_BAR(user_data);
    if (!self->tab_view) return;
    AdwTabView* view = orion_webview_tab_view_get_actual_view(self->tab_view);
    if (!view) return;
    AdwTabPage* page = adw_tab_view_get_selected_page(view);
    if (!page) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    GtkWidget* child = adw_tab_page_get_child(page);
    if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) return;
    GAction* close_tab_action = g_action_map_lookup_action(G_ACTION_MAP(win), "close-tab");
    if (!close_tab_action) return;
    GVariant* id = g_variant_new_int64(orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(child)).value);
    g_action_activate(close_tab_action, id);
}

static void
on_compact_active_middle_released(GtkGestureClick* gesture, gint /*n_press*/, gdouble /*x*/, gdouble /*y*/, gpointer user_data)
{
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    on_compact_active_close_clicked(nullptr, user_data);
}

static void
tab_bar_init(TabBar* self)
{
    g_type_ensure(ORION_TYPE_FILTER_SELECTION_MODEL);
    g_type_ensure(APP_TYPE_FORCED_SIZE_CONTAINER);
    g_type_ensure(ORION_TYPE_TAB_ANIM_BOX);
    gtk_widget_init_template(GTK_WIDGET(self));

    self->compact_inactive_width = 148;
    self->compact_active_width = 340;
    self->compact_show_titles = true;

    // Dedicated active tab slot for Safari Compact Tabs (hosts the live address_entry_overlay
    // + subtle hover close button when multiple tabs are open)
    self->compact_active_slot = GTK_OVERLAY(gtk_overlay_new());
    g_object_ref_sink(self->compact_active_slot);
    gtk_widget_add_css_class(GTK_WIDGET(self->compact_active_slot), "orion-compact-active-tab");
    gtk_widget_set_valign(GTK_WIDGET(self->compact_active_slot), GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(GTK_WIDGET(self->compact_active_slot), FALSE);

    self->compact_active_close_btn = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(self->compact_active_close_btn, "flat");
    gtk_widget_add_css_class(self->compact_active_close_btn, "orion-compact-active-close");
    gtk_widget_set_tooltip_text(self->compact_active_close_btn, _("Close Tab"));
    gtk_widget_set_halign(self->compact_active_close_btn, GTK_ALIGN_START);
    gtk_widget_set_valign(self->compact_active_close_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focusable(self->compact_active_close_btn, FALSE);
    g_signal_connect(self->compact_active_close_btn, "clicked", G_CALLBACK(on_compact_active_close_clicked), self);
    gtk_overlay_add_overlay(self->compact_active_slot, self->compact_active_close_btn);

    GtkGesture* mid_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(mid_click), GDK_BUTTON_MIDDLE);
    g_signal_connect(mid_click, "released", G_CALLBACK(on_compact_active_middle_released), self);
    gtk_widget_add_controller(GTK_WIDGET(self->compact_active_slot), GTK_EVENT_CONTROLLER(mid_click));
}

static void
on_switch_pill_anim_value(double value, gpointer user_data)
{
    TabBar* self = APP_TAB_BAR(user_data);
    self->switch_pill_progress = std::clamp(value, 0.0, 1.0);
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
on_switch_pill_anim_done(AdwAnimation* anim, gpointer user_data)
{
    TabBar* self = APP_TAB_BAR(user_data);
    if (self->switch_pill_anim == anim) {
        g_clear_object(&self->switch_pill_anim);
    }
    self->switch_pill_active = false;
    self->switch_pill_progress = 1.0;
    gtk_widget_remove_css_class(GTK_WIDGET(self), "orion-tab-switching");
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
tab_bar_stop_switch_pill_anim(TabBar* self)
{
    if (!self) return;
    if (self->switch_pill_anim) {
        g_signal_handlers_disconnect_by_data(self->switch_pill_anim, self);
        adw_animation_pause(self->switch_pill_anim);
        g_clear_object(&self->switch_pill_anim);
    }
    self->switch_pill_active = false;
    self->compact_switch_pending = false;
    self->switch_pill_progress = 1.0;
    gtk_widget_remove_css_class(GTK_WIDGET(self), "orion-tab-switching");
}

static void
tab_bar_start_switch_pill_anim(TabBar* self, const graphene_rect_t& from_rect)
{
    if (!self || from_rect.size.width < 4.0f || from_rect.size.height < 4.0f) return;
    tab_bar_stop_switch_pill_anim(self);

    self->switch_from_rect = from_rect;
    self->switch_pill_progress = 0.0;
    self->switch_pill_active = true;
    gtk_widget_add_css_class(GTK_WIDGET(self), "orion-tab-switching");

    AdwAnimationTarget* target = adw_callback_animation_target_new(on_switch_pill_anim_value, self, nullptr);
    AdwSpringParams* spring = adw_spring_params_new(1.0, 1.0, 560.0);
    AdwAnimation* anim = adw_spring_animation_new(GTK_WIDGET(self), 0.0, 1.0, spring, target);
    adw_spring_animation_set_clamp(ADW_SPRING_ANIMATION(anim), TRUE);
    adw_spring_params_unref(spring);
    g_signal_connect(anim, "done", G_CALLBACK(on_switch_pill_anim_done), self);
    self->switch_pill_anim = anim;
    adw_animation_play(anim);
}

static void
tab_bar_dispose(GObject* object)
{
    orion::log_verbose("tab_bar_dispose");
    TabBar* self = APP_TAB_BAR(object);
    tab_bar_stop_switch_pill_anim(self);
    if (self->compact_scroll_idle_id != 0) {
        g_source_remove(self->compact_scroll_idle_id);
        self->compact_scroll_idle_id = 0;
    }
    if (self->tab_width_anim) {
        g_signal_handlers_disconnect_by_data(self->tab_width_anim, self);
        adw_animation_pause(self->tab_width_anim);
        g_clear_object(&self->tab_width_anim);
    }
    if (self->compact_active_slot && self->compact_address_widget) {
        if (gtk_overlay_get_child(self->compact_active_slot) == self->compact_address_widget) {
            gtk_overlay_set_child(self->compact_active_slot, nullptr);
        }
        self->compact_address_widget = nullptr;
    }
    if (self->compact_active_slot) {
        if (GtkWidget* parent = gtk_widget_get_parent(GTK_WIDGET(self->compact_active_slot))) {
            if (GTK_IS_BOX(parent)) {
                gtk_box_remove(GTK_BOX(parent), GTK_WIDGET(self->compact_active_slot));
            }
        }
        g_clear_object(&self->compact_active_slot);
    }
    tab_bar_unbind_tab_view(self);
    G_OBJECT_CLASS(tab_bar_parent_class)->dispose(object);
}

static GVariant*
int64_target_from_id(GtkListItem* item, int64_t id)
{
    return g_variant_new_int64(id);
}

static gchar*
tab_debug_info(GtkListItem* item, double seq_num)
{
    AdwTabPage* adw_tab_page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(adw_tab_page));
    orion::TabId tab_id = orion_webview_tab_container_get_id(container);
    std::string id_str = "[" + std::to_string(tab_id.value) + "; " + std::to_string(seq_num) + "]";
    return g_strdup(id_str.c_str());
}

static void
on_context_menu_closed(GtkPopoverMenu* self, gpointer user_data)
{
    g_idle_add_once((GSourceOnceFunc)gtk_widget_unparent, self);
}

static void
on_tab_middle_pressed(GtkGestureClick* self)
{
    gtk_gesture_set_state(GTK_GESTURE(self), GTK_EVENT_SEQUENCE_CLAIMED);
}

static void
on_tab_middle_released(GtkGestureClick* self, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    GtkWidget* row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(row));
    if(!win) return;
    GtkListItem* item = GTK_LIST_ITEM(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));

    GAction* close_tab_action = g_action_map_lookup_action(G_ACTION_MAP(win), "close-tab");
    g_return_if_fail(close_tab_action);
    GVariant* id = g_variant_new_int64(orion_webview_tab_container_get_id(container).value);
    g_action_activate(close_tab_action, id);
}

static gboolean
is_audio_indicator_visible(GtkListItem* item, gboolean is_playing_audio, gboolean is_muted)
{
    return is_playing_audio || is_muted;
}

static gchar*
audio_indicator_icon_name(GtkListItem* item, gboolean is_muted)
{
    return g_strdup(is_muted ? "ph-speaker-x-symbolic" : "ph-speaker-high-symbolic");
}

static gchar*
audio_indicator_tooltip(GtkListItem* item, gboolean is_muted)
{
    return g_strdup(is_muted ? _("Unmute Tab") : _("Mute Tab"));
}


static void
on_tab_audio_button_clicked(GtkButton* button, gpointer user_data)
{
    GtkListItem* item = GTK_LIST_ITEM(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    orion_webview_tab_container_set_is_muted(container, !orion_webview_tab_container_get_is_muted(container));
}

static void
on_tab_secondary_released(GtkGestureClick* self, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    GtkWidget* row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self));
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(row));
    if(!win) return;
    GtkListItem* item = GTK_LIST_ITEM(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));


    orion::GetOtherTabIdsQuery other_tab_ids_query{};
    other_tab_ids_query.exclude_tab_id = orion_webview_tab_container_get_id(container);

    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper tab_page_weak(page);
    orion::gtk::WeakRefWrapper row_weak(row);

    GdkRectangle rect{.x = (int)x, .y = (int)y, .width = 1, .height = 1};
    

    global_core_api->get_other_tab_ids(other_tab_ids_query, [win_weak,tab_page_weak,row_weak,rect](orion::GetOtherTabIdsReply reply){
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
            [row_weak,rect,menu](orion::Error err){
                defer([menu]{ g_object_unref(menu); });
                VERIFY_LOG(err);
                auto row_strong = row_weak.lock();
                if (!row_strong) return;
                GtkWidget* row = GTK_WIDGET(row_strong.get());
                
                GtkWidget* popover = gtk_popover_menu_new_from_model_full(G_MENU_MODEL(menu), GTK_POPOVER_MENU_NESTED);
                //g_object_unref(menu);
                gtk_widget_set_parent(popover, row);

                gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
                gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
                
                g_signal_connect(popover, "closed", G_CALLBACK(on_context_menu_closed), NULL);
                gtk_popover_popup(GTK_POPOVER(popover));
            });
    });
}

static void
on_tab_secondary_pressed(GtkGestureClick* self)
{
    gtk_gesture_set_state(GTK_GESTURE(self), GTK_EVENT_SEQUENCE_CLAIMED);
}

static gboolean
on_event_controller_scroll_scroll(GtkScrolledWindow* scrolled_win, gdouble dx, gdouble dy, GtkEventControllerScroll* self)
{
    GtkAdjustment* hadjustment = gtk_scrolled_window_get_hadjustment(scrolled_win);
    GdkDevice* device = gtk_event_controller_get_current_event_device(GTK_EVENT_CONTROLLER(self));
    if(gdk_device_get_source(device) == GDK_SOURCE_MOUSE)
    {
        gtk_adjustment_set_value(hadjustment, CLAMP(gtk_adjustment_get_value(hadjustment)+gtk_adjustment_get_step_increment(hadjustment)*dy, gtk_adjustment_get_lower(hadjustment), gtk_adjustment_get_upper(hadjustment)));
        return true;
    }
    else
    {
        return false;
    }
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

static void
on_preview_picture_map(GtkPicture* picture, GtkListItem* item)
{
    if(!gtk_list_item_get_selected(item))
    {
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(gtk_list_item_get_child(item)));
        orion::ProfileId profile_id = main_window_get_current_profile_id(win);

        AdwTabPage* page = ADW_TAB_PAGE(gtk_list_item_get_item(item));
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
        orion::TabId id = orion_webview_tab_container_get_id(container);

        orion::gtk::WeakRefWrapper picture_weak(picture);
        global_core_api->get_setting(profile_id, orion::settings::tabs::show_tab_preview_on_hover,
            [picture_weak,id](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);
                if(!reply.value) return;

                global_core_api->get_tabs({id},
                    [picture_weak](orion::GetTabsReply reply){
                        VERIFY_LOG(reply.err);

                        if(reply.tabs.empty()) return;

                        std::vector<uint8_t>& image_data = reply.tabs.at(0).snapshot_image; 

                        auto picture_strong = picture_weak.lock();
                        if(!picture_strong) return;

                        GtkPicture* picture = GTK_PICTURE(picture_strong.get());
                        /*
                        if(!gtk_widget_get_root(GTK_WIDGET(popover)))
                        {
                            //NOTE: this is known to be reached when cancelling a tab dnd operation over itself,
                            //the tab will get transferred, which will cause the popover to lose its root widget while our async callbacks go through
                            orion::log_debug("on_tab_event_controller_motion_enter: attempting to popup popover, but it is not inside the widget structure");
                            return;
                        }
                            */

                        if(!(image_data.size()))
                        {
                            //gtk_widget_set_visible(GTK_WIDGET(picture), false);
                        }
                        else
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
                            //gtk_widget_set_visible(GTK_WIDGET(picture), true);
                        }
                    });
            });
    }
    else
    {
        orion::log_verbose("on_preview_picture_map: mapped supposedly invisible picture");
    }
}

static TabBar*
get_tab_bar(GtkListItem* item, MainWindow* win)
{
    if(!win) return NULL;
    TabBar* tab_bar = APP_TAB_BAR(gtk_widget_get_ancestor(gtk_list_item_get_child(item), APP_TAB_BAR_TYPE));
    return tab_bar ? g_object_ref(tab_bar) : NULL;
}

// static gboolean
// get_models_have_items(GtkListItem* item, GListModel* unpinned_model, GListModel* pinned_model)
// {
//     if(!unpinned_model) return false;
//     if(!pinned_model) return false;
    
//     return g_list_model_get_n_items(unpinned_model) && g_list_model_get_n_items(pinned_model);
// }

static gboolean
get_models_have_items(GtkListItem* item, uint unpinned_n_items, uint pinned_n_items)
{   
    return unpinned_n_items && pinned_n_items;
}

// static GtkPropagationPhase
// get_preview_event_controller_propagation_phase(GVariant* state)
// {
//     if(g_variant_get_boolean(state))
//     {
//         return GTK_PHASE_TARGET;
//     }
//     else
//     {
//         return GTK_PHASE_NONE;
//     }
// }

// static int
// transform_preview_event_controller_propagation_phase(GBinding* binding, const GValue* from_value, GValue* to_value, gpointer user_data)
// {
//     GVariant* var = g_value_get_variant(from_value);
//     if(var)
//     {
//         g_value_set_enum(to_value, get_preview_event_controller_propagation_phase(var));
//         return TRUE;
//     }
//     else
//     {
//         return false;
//     }
// }


// static void
// preview_event_controller_bind_propagation_phase(GtkEventController* preview_event_controller, GParamSpec* pspec, GtkWidget* box)
// {
//     GtkRoot* root = gtk_widget_get_root(box);
//     if(!MAIN_IS_WINDOW(root))
//     {
//         GBinding* binding = G_BINDING(g_object_get_data(G_OBJECT(preview_event_controller), "phase-binding"));
//         if(binding)
//         {
//             g_binding_unbind(binding);
//             g_object_set_data(G_OBJECT(preview_event_controller), "phase-binding", NULL);
//         }
//         return;
//     }

//     GAction* setting = g_action_map_lookup_action(G_ACTION_MAP(root), "show-tab-preview-on-hover");
//     GBinding* binding = g_object_bind_property_full(setting, "state", preview_event_controller, "propagation-phase",
//         GBindingFlags(G_BINDING_DEFAULT | G_BINDING_SYNC_CREATE), transform_preview_event_controller_propagation_phase, NULL, NULL, NULL);
//     g_object_set_data(G_OBJECT(preview_event_controller), "phase_binding", binding);
// }

static void
preview_popover_notify_setting(GAction* setting, GParamSpec* pspec, GtkPopover* preview_popover)
{
    GVariant* state = g_action_get_state(setting);
    defer([state]{ g_variant_unref(state); });
    if(!g_variant_get_boolean(state))
    {
        gtk_popover_popdown(preview_popover);
    }
}

namespace {

std::string
format_tab_bar_tooltip(AdwTabPage* page, OrionWebviewTabContent* content)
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

GtkWidget*
find_tab_pill_widget(GtkWidget* row)
{
    if (!row) return nullptr;
    if (gtk_widget_has_css_class(row, "tab")) {
        return row;
    }
    for (GtkWidget* ch = gtk_widget_get_first_child(row); ch != nullptr; ch = gtk_widget_get_next_sibling(ch)) {
        if (gtk_widget_has_css_class(ch, "tab")) {
            return ch;
        }
    }
    return row;
}

struct TabBarSleepingWatcher {
    GWeakRef row_weak;
    GWeakRef page_weak;
    GWeakRef content_weak;
    gulong suspended_handler_id = 0;
    gulong title_handler_id = 0;
    gulong icon_handler_id = 0;
    gulong selected_handler_id = 0;

    TabBarSleepingWatcher()
    {
        g_weak_ref_init(&row_weak, nullptr);
        g_weak_ref_init(&page_weak, nullptr);
        g_weak_ref_init(&content_weak, nullptr);
    }

    ~TabBarSleepingWatcher()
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
            if (selected_handler_id != 0) {
                g_signal_handler_disconnect(page_obj, selected_handler_id);
            }
            g_object_unref(page_obj);
        }
        title_handler_id = 0;
        icon_handler_id = 0;
        selected_handler_id = 0;
        g_weak_ref_set(&page_weak, nullptr);

        if (GtkWidget* row = GTK_WIDGET(g_weak_ref_get(&row_weak))) {
            gtk_widget_remove_css_class(row, "cirrus-tab-sleeping");
            if (GtkWidget* tab_pill = find_tab_pill_widget(row)) {
                gtk_widget_remove_css_class(tab_pill, "selected");
            }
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

        if (GtkWidget* tab_pill = find_tab_pill_widget(row)) {
            if (page && adw_tab_page_get_selected(page)) {
                gtk_widget_add_css_class(tab_pill, "selected");
            } else {
                gtk_widget_remove_css_class(tab_pill, "selected");
            }
        }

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

        std::string tooltip = format_tab_bar_tooltip(page, content);
        gtk_widget_set_tooltip_text(row, tooltip.empty() ? nullptr : tooltip.c_str());
    }

    void bind(OrionTabAnimBox* anim_box, GtkWidget* row_box)
    {
        unbind();
        if (!anim_box) return;

        GtkWidget* target_row = row_box ? row_box : orion_tab_anim_box_get_child(anim_box);
        g_weak_ref_set(&row_weak, target_row);

        AdwTabPage* page = orion_tab_anim_box_get_page(anim_box);
        if (!page) return;

        g_weak_ref_set(&page_weak, page);
        title_handler_id = g_signal_connect(page, "notify::title", G_CALLBACK(on_page_or_content_notify), this);
        icon_handler_id = g_signal_connect(page, "notify::icon", G_CALLBACK(on_page_or_content_notify), this);
        selected_handler_id = g_signal_connect(page, "notify::selected", G_CALLBACK(on_page_or_content_notify), this);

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
        auto* self = static_cast<TabBarSleepingWatcher*>(user_data);
        self->sync();
    }

    static void on_anim_box_notify_page(GObject* obj, GParamSpec* /*pspec*/, gpointer user_data)
    {
        auto* self = static_cast<TabBarSleepingWatcher*>(user_data);
        OrionTabAnimBox* anim_box = ORION_TAB_ANIM_BOX(obj);
        self->bind(anim_box, orion_tab_anim_box_get_child(anim_box));
    }
};

constexpr const char* k_tab_bar_sleeping_watcher_key = "cirrus-tab-bar-sleeping-watcher";

void
ensure_tab_bar_sleeping_watcher(OrionTabAnimBox* anim_box, GtkWidget* row_box)
{
    if (!anim_box) return;
    auto* watcher = static_cast<TabBarSleepingWatcher*>(
        g_object_get_data(G_OBJECT(anim_box), k_tab_bar_sleeping_watcher_key));
    if (!watcher) {
        watcher = new TabBarSleepingWatcher();
        g_signal_connect(
            anim_box, "notify::page", G_CALLBACK(TabBarSleepingWatcher::on_anim_box_notify_page), watcher);
        g_object_set_data_full(
            G_OBJECT(anim_box),
            k_tab_bar_sleeping_watcher_key,
            watcher,
            [](gpointer data) { delete static_cast<TabBarSleepingWatcher*>(data); });
    }
    watcher->bind(anim_box, row_box);
}

} // namespace

static void
preview_popover_bind_to_setting(GtkPopover* preview_popover, GParamSpec* pspec, GtkWidget* box)
{
    GtkWidget* parent = box ? gtk_widget_get_parent(box) : nullptr;
    GtkRoot* root = gtk_widget_get_root(box);
    if(!MAIN_IS_WINDOW(root))
    {
        if (parent && ORION_IS_TAB_ANIM_BOX(parent) && !orion_tab_anim_box_get_page(ORION_TAB_ANIM_BOX(parent)))
        {
            if (auto* watcher = static_cast<TabBarSleepingWatcher*>(
                    g_object_get_data(G_OBJECT(parent), k_tab_bar_sleeping_watcher_key)))
            {
                watcher->unbind();
            }
        }
        //gtk_popover_popdown(preview_popover); should be unnecessary
        return;
    }

    if (parent && ORION_IS_TAB_ANIM_BOX(parent))
    {
        ensure_tab_bar_sleeping_watcher(ORION_TAB_ANIM_BOX(parent), box);
    }

    GAction* setting = g_action_map_lookup_action(G_ACTION_MAP(root), "show-tab-preview-on-hover");

    GVariant* state = g_action_get_state(setting);
    defer([state]{ g_variant_unref(state); });
    if(!g_variant_get_boolean(state))
    {
        gtk_popover_popdown(preview_popover);
    }

    g_signal_connect_object(setting, "notify::state", G_CALLBACK(preview_popover_notify_setting), preview_popover, G_CONNECT_DEFAULT);
}

static void
on_preview_event_controller_enter(GtkPopover* preview_popover, gdouble x, gdouble y, GtkEventController* controller)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(preview_popover));
    g_assert(MAIN_IS_WINDOW(root));

    GAction* setting = g_action_map_lookup_action(G_ACTION_MAP(root), "show-tab-preview-on-hover");

    GVariant* state = g_action_get_state(setting);
    defer([state]{ g_variant_unref(state); });
    if(g_variant_get_boolean(state))
    {
        orion::gtk::install_popover_window_clamp(preview_popover, 6, 10);
        orion::gtk::clamp_popover_to_window(preview_popover, nullptr, 6, 10);
        gtk_popover_popup(preview_popover);
    }
}


static void
tab_bar_snapshot_swipe_highlight(TabBar* tab_bar, GtkWidget* widget, GtkSnapshot* snapshot, const graphene_point_t& scroller_origin)
{
    if (std::abs(tab_bar->swipe_progress) < 1e-4) {
        return;
    }

    GtkWidget* selected_row = nullptr;
    for (GtkWidget* row = gtk_widget_get_first_child(GTK_WIDGET(tab_bar->unpinned_view));
         row != nullptr;
         row = gtk_widget_get_next_sibling(row)) {
        if ((gtk_widget_get_state_flags(row) & GTK_STATE_FLAG_SELECTED) != 0) {
            selected_row = row;
            break;
        }
    }
    if (!selected_row) {
        return;
    }

    graphene_rect_t sel_rect{};
    if (!gtk_widget_compute_bounds(selected_row, widget, &sel_rect)) {
        return;
    }
    sel_rect.origin.x += 4.0f;
    sel_rect.size.width = std::max(8.0f, sel_rect.size.width - 8.0f);
    sel_rect.origin.y += 2.0f;
    sel_rect.size.height = std::max(8.0f, sel_rect.size.height - 4.0f);

    GtkWidget* neighbor = (tab_bar->swipe_progress > 0.0)
        ? gtk_widget_get_next_sibling(selected_row)
        : gtk_widget_get_prev_sibling(selected_row);

    graphene_rect_t pill_rect = sel_rect;
    const float raw_t = static_cast<float>(std::abs(tab_bar->swipe_progress));
    const float eased_t = raw_t * raw_t * (3.0f - 2.0f * raw_t);

    graphene_rect_t nbr_rect{};
    if (neighbor && gtk_widget_compute_bounds(neighbor, widget, &nbr_rect)) {
        nbr_rect.origin.x += 4.0f;
        nbr_rect.size.width = std::max(8.0f, nbr_rect.size.width - 8.0f);
        nbr_rect.origin.y += 2.0f;
        nbr_rect.size.height = std::max(8.0f, nbr_rect.size.height - 4.0f);

        pill_rect.origin.x = sel_rect.origin.x + (nbr_rect.origin.x - sel_rect.origin.x) * eased_t;
        pill_rect.origin.y = sel_rect.origin.y + (nbr_rect.origin.y - sel_rect.origin.y) * eased_t;
        pill_rect.size.width = sel_rect.size.width + (nbr_rect.size.width - sel_rect.size.width) * eased_t;
        pill_rect.size.height = sel_rect.size.height + (nbr_rect.size.height - sel_rect.size.height) * eased_t;
    } else {
        // Subtle rubber-band displacement at strip boundary
        pill_rect.origin.x += static_cast<float>(tab_bar->swipe_progress) * 14.0f;
    }

    const float scroller_w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window)));
    const float scroller_h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window)));
    const graphene_rect_t clip_rect = GRAPHENE_RECT_INIT(scroller_origin.x, scroller_origin.y, scroller_w, scroller_h);

    const gboolean dark = adw_style_manager_get_dark(adw_style_manager_get_default());
    const float alpha = 0.24f + 0.14f * eased_t;
    const GdkRGBA fill = dark
        ? GdkRGBA{ 1.0f, 1.0f, 1.0f, alpha * 0.65f }
        : GdkRGBA{ 1.0f, 1.0f, 1.0f, alpha * 1.45f };
    const GdkRGBA rim = dark
        ? GdkRGBA{ 1.0f, 1.0f, 1.0f, 0.16f }
        : GdkRGBA{ 0.0f, 0.0f, 0.0f, 0.08f };

    const float radius = std::min(pill_rect.size.height * 0.5f, 10.0f);
    GskRoundedRect rounded{};
    gsk_rounded_rect_init_from_rect(&rounded, &pill_rect, radius);

    gtk_snapshot_push_clip(snapshot, &clip_rect);
    gtk_snapshot_push_rounded_clip(snapshot, &rounded);
    gtk_snapshot_append_color(snapshot, &fill, &pill_rect);
    gtk_snapshot_pop(snapshot);
    const float widths[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    const GdkRGBA colors[4] = { rim, rim, rim, rim };
    gtk_snapshot_append_border(snapshot, &rounded, widths, colors);
    gtk_snapshot_pop(snapshot);
}

/* ============================================================================
 * Safari Compact Tabs Engine
 * Unified single-row tab strip where the ACTIVE TAB *IS* the live interactive
 * URL/address capsule in its exact tab-order slot (zero duplicate active tab).
 * ============================================================================ */

namespace {

struct CompactTabRowRefs {
    GWeakRef tab_bar_weak;
    GWeakRef page_weak;
    GtkWidget* pill = nullptr;
    GtkImage* favicon = nullptr;
    GtkSpinner* spinner = nullptr;
    GtkLabel* title_label = nullptr;
    GtkButton* audio_btn = nullptr;
    GtkWidget* capture_dot = nullptr;
    bool is_pinned = false;

    CompactTabRowRefs()
    {
        g_weak_ref_init(&tab_bar_weak, nullptr);
        g_weak_ref_init(&page_weak, nullptr);
    }

    ~CompactTabRowRefs()
    {
        g_weak_ref_clear(&tab_bar_weak);
        g_weak_ref_clear(&page_weak);
    }
};

void
sync_compact_tab_row(CompactTabRowRefs* refs)
{
    if (!refs || !refs->pill) return;
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&refs->page_weak));
    if (!page) return;
    defer([page]{ g_object_unref(page); });

    const gboolean loading = adw_tab_page_get_loading(page);
    GIcon* icon = adw_tab_page_get_icon(page);
    const char* title = adw_tab_page_get_title(page);

    if (refs->favicon) {
        gtk_image_set_from_gicon(refs->favicon, icon);
        gtk_widget_set_visible(GTK_WIDGET(refs->favicon), !loading);
    }
    if (refs->spinner) {
        gtk_widget_set_visible(GTK_WIDGET(refs->spinner), loading);
        gtk_spinner_set_spinning(refs->spinner, loading);
    }
    if (refs->title_label) {
        gtk_label_set_label(refs->title_label, (title && title[0] != '\0') ? title : _("New Tab"));
    }

    OrionWebviewTabContent* content = nullptr;
    GtkWidget* page_child = adw_tab_page_get_child(page);
    if (page_child && ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) {
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(page_child);
        const gboolean playing = orion_webview_tab_container_get_is_playing_audio(container);
        const gboolean muted = orion_webview_tab_container_get_is_muted(container);
        const gboolean capturing = orion_webview_tab_container_get_is_capturing_media(container);
        if (refs->audio_btn) {
            gtk_widget_set_visible(GTK_WIDGET(refs->audio_btn), playing || muted);
            gtk_button_set_icon_name(refs->audio_btn, muted ? "ph-speaker-x-symbolic" : "ph-speaker-high-symbolic");
            gtk_widget_set_tooltip_text(GTK_WIDGET(refs->audio_btn), muted ? _("Unmute Tab") : _("Mute Tab"));
        }
        if (refs->capture_dot) {
            gtk_widget_set_visible(refs->capture_dot, capturing);
        }
        content = orion_webview_tab_container_get_content(container);
    }

    const bool sleeping = content && (orion_webview_tab_content_get_is_suspended(content) != FALSE);
    if (sleeping) {
        gtk_widget_add_css_class(refs->pill, "cirrus-tab-sleeping");
    } else {
        gtk_widget_remove_css_class(refs->pill, "cirrus-tab-sleeping");
    }

    std::string tip = format_tab_bar_tooltip(page, content);
    gtk_widget_set_tooltip_text(refs->pill, tip.empty() ? nullptr : tip.c_str());
}

void
on_compact_tab_page_notify(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    sync_compact_tab_row(static_cast<CompactTabRowRefs*>(user_data));
}

void
on_compact_tab_pinned_notify(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    auto* refs = static_cast<CompactTabRowRefs*>(user_data);
    if (TabBar* tb = APP_TAB_BAR(g_weak_ref_get(&refs->tab_bar_weak))) {
        tab_bar_rebuild_compact_strip(tb);
        g_object_unref(tb);
    }
}

void
close_compact_tab_page(GtkWidget* anchor, AdwTabPage* page)
{
    if (!anchor || !page) return;
    GtkRoot* root = gtk_widget_get_root(anchor);
    if (!root || !MAIN_IS_WINDOW(root)) return;
    GtkWidget* child = adw_tab_page_get_child(page);
    if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) return;
    GAction* close_action = g_action_map_lookup_action(G_ACTION_MAP(root), "close-tab");
    if (!close_action) return;
    GVariant* id = g_variant_new_int64(orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(child)).value);
    g_action_activate(close_action, id);
}

void
on_compact_tab_primary_released(GtkGestureClick* gesture, gint /*n_press*/, gdouble /*x*/, gdouble /*y*/, gpointer user_data)
{
    auto* refs = static_cast<CompactTabRowRefs*>(user_data);
    TabBar* tb = APP_TAB_BAR(g_weak_ref_get(&refs->tab_bar_weak));
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&refs->page_weak));
    defer([tb]{ if (tb) g_object_unref(tb); });
    defer([page]{ if (page) g_object_unref(page); });
    if (!tb || !page || !tb->tab_view) return;

    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    if (AdwTabView* view = orion_webview_tab_view_get_actual_view(tb->tab_view)) {
        adw_tab_view_set_selected_page(view, page);
    }
}

void
on_compact_tab_middle_released(GtkGestureClick* gesture, gint /*n_press*/, gdouble /*x*/, gdouble /*y*/, gpointer user_data)
{
    auto* refs = static_cast<CompactTabRowRefs*>(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&refs->page_weak));
    if (!page) return;
    defer([page]{ g_object_unref(page); });
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    close_compact_tab_page(refs->pill, page);
}

void
on_compact_tab_secondary_released(GtkGestureClick* gesture, gint /*n_press*/, gdouble x, gdouble y, gpointer user_data)
{
    auto* refs = static_cast<CompactTabRowRefs*>(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&refs->page_weak));
    if (!page || !refs->pill) return;
    defer([page]{ g_object_unref(page); });

    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    GtkRoot* root = gtk_widget_get_root(refs->pill);
    if (!root || !MAIN_IS_WINDOW(root)) return;
    MainWindow* win = MAIN_WINDOW(root);

    GtkWidget* child = adw_tab_page_get_child(page);
    if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) return;
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(child);

    orion::GetOtherTabIdsQuery other_tab_ids_query{};
    other_tab_ids_query.exclude_tab_id = orion_webview_tab_container_get_id(container);

    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper page_weak(page);
    orion::gtk::WeakRefWrapper pill_weak(refs->pill);
    GdkRectangle rect{.x = static_cast<int>(x), .y = static_cast<int>(y), .width = 1, .height = 1};

    global_core_api->get_other_tab_ids(other_tab_ids_query, [win_weak, page_weak, pill_weak, rect](orion::GetOtherTabIdsReply reply){
        VERIFY_LOG(reply.err);
        auto win_strong = win_weak.lock();
        auto page_strong = page_weak.lock();
        if (!win_strong || !page_strong) return;

        MainWindow* w = MAIN_WINDOW(win_strong.get());
        AdwTabPage* p = ADW_TAB_PAGE(page_strong.get());
        AdwTabView* tv = orion_webview_tab_view_get_actual_view(main_window_get_webview_tab_view(w));

        GMenu* menu = g_menu_new();
        orion::gtk::fill_tab_context_menu(menu, w, tv, p, reply, orion::gtk::CreateTabContextMenuType::sidebar,
            [pill_weak, rect, menu](orion::Error err){
                defer([menu]{ g_object_unref(menu); });
                VERIFY_LOG(err);
                auto pill_strong = pill_weak.lock();
                if (!pill_strong) return;
                GtkWidget* anchor = GTK_WIDGET(pill_strong.get());
                GtkWidget* popover = gtk_popover_menu_new_from_model_full(G_MENU_MODEL(menu), GTK_POPOVER_MENU_NESTED);
                gtk_widget_set_parent(popover, anchor);
                gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
                gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
                g_signal_connect(popover, "closed", G_CALLBACK(on_context_menu_closed), nullptr);
                gtk_popover_popup(GTK_POPOVER(popover));
            });
    });
}

void
on_compact_tab_close_clicked(GtkButton* /*btn*/, gpointer user_data)
{
    auto* refs = static_cast<CompactTabRowRefs*>(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&refs->page_weak));
    if (!page) return;
    defer([page]{ g_object_unref(page); });
    close_compact_tab_page(refs->pill, page);
}

void
on_compact_tab_audio_clicked(GtkButton* /*btn*/, gpointer user_data)
{
    auto* refs = static_cast<CompactTabRowRefs*>(user_data);
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&refs->page_weak));
    if (!page) return;
    defer([page]{ g_object_unref(page); });
    GtkWidget* child = adw_tab_page_get_child(page);
    if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) return;
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(child);
    orion_webview_tab_container_set_is_muted(container, !orion_webview_tab_container_get_is_muted(container));
}

GtkWidget*
create_compact_tab_widget(TabBar* self, AdwTabPage* page, bool is_pinned, bool is_selected)
{
    auto* refs = new CompactTabRowRefs();
    g_weak_ref_set(&refs->tab_bar_weak, self);
    g_weak_ref_set(&refs->page_weak, page);
    refs->is_pinned = is_pinned;

    GtkWidget* pill = gtk_overlay_new();
    refs->pill = pill;
    gtk_widget_add_css_class(pill, is_pinned ? "orion-compact-pinned-tab" : "orion-compact-tab");
    if (is_selected) {
        gtk_widget_add_css_class(pill, "selected");
    }
    gtk_widget_set_valign(pill, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(pill, FALSE);
    gtk_widget_set_hexpand(pill, FALSE);
    gtk_widget_set_size_request(pill, -1, -1);

    GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, is_pinned ? 0 : 6);
    gtk_widget_add_css_class(inner, "orion-compact-tab-inner");
    gtk_widget_set_halign(inner, is_pinned ? GTK_ALIGN_CENTER : GTK_ALIGN_FILL);
    gtk_widget_set_valign(inner, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(inner, !is_pinned);

    GtkWidget* icon_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(icon_box, GTK_ALIGN_CENTER);

    GtkWidget* favicon = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(favicon), 16);
    gtk_widget_set_valign(favicon, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(icon_box), favicon);
    refs->favicon = GTK_IMAGE(favicon);

    GtkWidget* spinner = gtk_spinner_new();
    gtk_widget_set_size_request(spinner, 15, 15);
    gtk_widget_set_valign(spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(spinner, FALSE);
    gtk_box_append(GTK_BOX(icon_box), spinner);
    refs->spinner = GTK_SPINNER(spinner);

    gtk_box_append(GTK_BOX(inner), icon_box);

    if (!is_pinned) {
        GtkWidget* title_lbl = gtk_label_new("");
        gtk_widget_add_css_class(title_lbl, "orion-compact-tab-title");
        gtk_label_set_ellipsize(GTK_LABEL(title_lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_single_line_mode(GTK_LABEL(title_lbl), TRUE);
        gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0f);
        gtk_widget_set_hexpand(title_lbl, TRUE);
        gtk_widget_set_halign(title_lbl, GTK_ALIGN_FILL);
        gtk_widget_set_visible(title_lbl, self->compact_show_titles);
        gtk_box_append(GTK_BOX(inner), title_lbl);
        refs->title_label = GTK_LABEL(title_lbl);

        GtkWidget* capture_dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(capture_dot, "orion-capture-dot");
        gtk_widget_set_size_request(capture_dot, 6, 6);
        gtk_widget_set_valign(capture_dot, GTK_ALIGN_CENTER);
        gtk_widget_set_visible(capture_dot, FALSE);
        gtk_box_append(GTK_BOX(inner), capture_dot);
        refs->capture_dot = capture_dot;

        GtkWidget* audio_btn = gtk_button_new_from_icon_name("ph-speaker-high-symbolic");
        gtk_widget_add_css_class(audio_btn, "flat");
        gtk_widget_add_css_class(audio_btn, "tab-audio-button");
        gtk_widget_set_valign(audio_btn, GTK_ALIGN_CENTER);
        gtk_widget_set_focusable(audio_btn, FALSE);
        gtk_widget_set_visible(audio_btn, FALSE);
        g_signal_connect(audio_btn, "clicked", G_CALLBACK(on_compact_tab_audio_clicked), refs);
        gtk_box_append(GTK_BOX(inner), audio_btn);
        refs->audio_btn = GTK_BUTTON(audio_btn);

        GtkWidget* close_btn = gtk_button_new_from_icon_name("window-close-symbolic");
        gtk_widget_add_css_class(close_btn, "flat");
        gtk_widget_add_css_class(close_btn, "orion-compact-tab-close");
        gtk_widget_set_tooltip_text(close_btn, _("Close Tab"));
        gtk_widget_set_halign(close_btn, GTK_ALIGN_END);
        gtk_widget_set_valign(close_btn, GTK_ALIGN_CENTER);
        gtk_widget_set_focusable(close_btn, FALSE);
        g_signal_connect(close_btn, "clicked", G_CALLBACK(on_compact_tab_close_clicked), refs);
        gtk_overlay_add_overlay(GTK_OVERLAY(pill), close_btn);
    }

    gtk_overlay_set_child(GTK_OVERLAY(pill), inner);

    // Click gestures: left selects tab, middle closes tab, right opens tab context menu
    GtkGesture* left_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(left_click), GDK_BUTTON_PRIMARY);
    g_signal_connect(left_click, "released", G_CALLBACK(on_compact_tab_primary_released), refs);
    gtk_widget_add_controller(pill, GTK_EVENT_CONTROLLER(left_click));

    GtkGesture* mid_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(mid_click), GDK_BUTTON_MIDDLE);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(mid_click), GTK_PHASE_CAPTURE);
    g_signal_connect(mid_click, "pressed", G_CALLBACK(on_tab_middle_pressed), nullptr);
    g_signal_connect(mid_click, "released", G_CALLBACK(on_compact_tab_middle_released), refs);
    gtk_widget_add_controller(pill, GTK_EVENT_CONTROLLER(mid_click));

    GtkGesture* right_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right_click), GDK_BUTTON_SECONDARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(right_click), GTK_PHASE_CAPTURE);
    g_signal_connect(right_click, "pressed", G_CALLBACK(on_tab_secondary_pressed), nullptr);
    g_signal_connect(right_click, "released", G_CALLBACK(on_compact_tab_secondary_released), refs);
    gtk_widget_add_controller(pill, GTK_EVENT_CONTROLLER(right_click));

    g_object_set_data_full(G_OBJECT(pill), "compact-tab-refs", refs, [](gpointer p){
        delete static_cast<CompactTabRowRefs*>(p);
    });

    auto bind_page_sig = [&](GObject* target, const char* sig, GCallback cb) {
        gulong id = g_signal_connect(target, sig, cb, refs);
        GWeakRef* wref = g_new0(GWeakRef, 1);
        g_weak_ref_init(wref, target);
        auto* pair = new std::pair<GWeakRef*, gulong>(wref, id);
        g_object_weak_ref(G_OBJECT(pill), [](gpointer data, GObject* /*where_object_was*/){
            auto* p = static_cast<std::pair<GWeakRef*, gulong>*>(data);
            if (GObject* obj = G_OBJECT(g_weak_ref_get(p->first))) {
                if (g_signal_handler_is_connected(obj, p->second)) {
                    g_signal_handler_disconnect(obj, p->second);
                }
                g_object_unref(obj);
            }
            g_weak_ref_clear(p->first);
            g_free(p->first);
            delete p;
        }, pair);
    };

    bind_page_sig(G_OBJECT(page), "notify::title", G_CALLBACK(on_compact_tab_page_notify));
    bind_page_sig(G_OBJECT(page), "notify::icon", G_CALLBACK(on_compact_tab_page_notify));
    bind_page_sig(G_OBJECT(page), "notify::loading", G_CALLBACK(on_compact_tab_page_notify));
    bind_page_sig(G_OBJECT(page), "notify::pinned", G_CALLBACK(on_compact_tab_pinned_notify));

    if (GtkWidget* page_child = adw_tab_page_get_child(page);
        page_child && ORION_IS_WEBVIEW_TAB_CONTAINER(page_child)) {
        bind_page_sig(G_OBJECT(page_child), "notify::is-playing-audio", G_CALLBACK(on_compact_tab_page_notify));
        bind_page_sig(G_OBJECT(page_child), "notify::is-muted", G_CALLBACK(on_compact_tab_page_notify));
        bind_page_sig(G_OBJECT(page_child), "notify::is-capturing-media", G_CALLBACK(on_compact_tab_page_notify));
        if (OrionWebviewTabContent* content =
                orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(page_child))) {
            bind_page_sig(G_OBJECT(content), "notify::is-suspended", G_CALLBACK(on_compact_tab_page_notify));
        }
    }

    sync_compact_tab_row(refs);
    return pill;
}

gboolean
compact_scroll_active_into_view_idle(gpointer user_data)
{
    TabBar* self = APP_TAB_BAR(user_data);
    self->compact_scroll_idle_id = 0;
    if (!self->compact_scrolled_window || !self->compact_active_slot || !self->compact_strip_box) {
        return G_SOURCE_REMOVE;
    }
    GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(self->compact_scrolled_window);
    if (!hadj) return G_SOURCE_REMOVE;

    graphene_rect_t slot_bounds{};
    if (!gtk_widget_compute_bounds(GTK_WIDGET(self->compact_active_slot), GTK_WIDGET(self->compact_strip_box), &slot_bounds)) {
        return G_SOURCE_REMOVE;
    }

    const double val = gtk_adjustment_get_value(hadj);
    const double page_size = gtk_adjustment_get_page_size(hadj);
    const double slot_left = static_cast<double>(slot_bounds.origin.x);
    const double slot_right = slot_left + static_cast<double>(slot_bounds.size.width);

    if (slot_left < val + 8.0) {
        gtk_adjustment_set_value(hadj, std::max(0.0, slot_left - 8.0));
    } else if (slot_right > val + page_size - 8.0) {
        gtk_adjustment_set_value(hadj, std::max(0.0, slot_right - page_size + 8.0));
    }
    return G_SOURCE_REMOVE;
}

void
on_compact_pages_items_changed(GListModel* /*model*/, guint /*pos*/, guint /*removed*/, guint /*added*/, gpointer user_data)
{
    tab_bar_rebuild_compact_strip(APP_TAB_BAR(user_data));
}

void
on_compact_selected_page_notify(AdwTabView* /*view*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    TabBar* self = APP_TAB_BAR(user_data);
    if (self->switch_pill_active && self->has_compact_last_rect) {
        self->compact_from_rect = self->compact_last_rect;
        self->compact_switch_pending = true;
    } else if (self->compact_active_slot && gtk_widget_get_mapped(GTK_WIDGET(self->compact_active_slot))) {
        graphene_rect_t cur{};
        if (gtk_widget_compute_bounds(GTK_WIDGET(self->compact_active_slot), GTK_WIDGET(self), &cur) &&
            cur.size.width > 8.0f && cur.size.height > 8.0f) {
            self->compact_from_rect = cur;
            self->compact_switch_pending = true;
        }
    } else if (self->has_compact_last_rect) {
        self->compact_from_rect = self->compact_last_rect;
        self->compact_switch_pending = true;
    }
    tab_bar_rebuild_compact_strip(self);
}

} // namespace

static void
tab_bar_disconnect_compact_signals(TabBar* self)
{
    if (!self->tab_view) return;
    AdwTabView* view = orion_webview_tab_view_get_actual_view(self->tab_view);
    if (!view) return;
    if (self->compact_pages_changed_id != 0) {
        GtkSelectionModel* pages = adw_tab_view_get_pages(view);
        if (pages && g_signal_handler_is_connected(pages, self->compact_pages_changed_id)) {
            g_signal_handler_disconnect(pages, self->compact_pages_changed_id);
        }
        self->compact_pages_changed_id = 0;
    }
    if (self->compact_selected_page_id != 0) {
        if (g_signal_handler_is_connected(view, self->compact_selected_page_id)) {
            g_signal_handler_disconnect(view, self->compact_selected_page_id);
        }
        self->compact_selected_page_id = 0;
    }
}

static void
tab_bar_connect_compact_signals(TabBar* self)
{
    tab_bar_disconnect_compact_signals(self);
    if (!self->tab_view) return;
    AdwTabView* view = orion_webview_tab_view_get_actual_view(self->tab_view);
    if (!view) return;
    GtkSelectionModel* pages = adw_tab_view_get_pages(view);
    if (pages) {
        self->compact_pages_changed_id = g_signal_connect(
            pages, "items-changed", G_CALLBACK(on_compact_pages_items_changed), self);
    }
    self->compact_selected_page_id = g_signal_connect(
        view, "notify::selected-page", G_CALLBACK(on_compact_selected_page_notify), self);
}

static int
compute_compact_available_width(TabBar* self)
{
    // In Compact mode, compact_scrolled_window sits directly inside the horizontal flex row
    // (compact_toolbar_row -> middle_clamp -> middle_box) with hexpand=true, so its allocated
    // width IS the exact full available space between left controls and '+' + right controls.
    if (self->compact_scrolled_window) {
        const int scroller_w = gtk_widget_get_width(GTK_WIDGET(self->compact_scrolled_window));
        if (scroller_w > 120) {
            return scroller_w;
        }
    }
    for (GtkWidget* p = gtk_widget_get_parent(GTK_WIDGET(self)); p != nullptr; p = gtk_widget_get_parent(p)) {
        if (GTK_IS_CENTER_BOX(p)) {
            const int cb_w = gtk_widget_get_width(p);
            if (cb_w > 120) {
                GtkWidget* start_w = gtk_center_box_get_start_widget(GTK_CENTER_BOX(p));
                GtkWidget* end_w = gtk_center_box_get_end_widget(GTK_CENTER_BOX(p));
                const int sw = (start_w && gtk_widget_get_visible(start_w)) ? gtk_widget_get_width(start_w) : 0;
                const int ew = (end_w && gtk_widget_get_visible(end_w)) ? gtk_widget_get_width(end_w) : 0;
                const int free_w = cb_w - sw - ew - 54;
                if (free_w > 120) {
                    return free_w;
                }
            }
            break;
        }
    }
    return 920;
}

static void
tab_bar_update_compact_widths(TabBar* self)
{
    if (!self->compact_address_widget || !self->compact_scrolled_window || !self->compact_strip_box) {
        return;
    }

    int n_pinned = 0;
    int n_inactive = 0;
    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->compact_strip_box));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (gtk_widget_has_css_class(ch, "orion-compact-pinned-tab")) {
            ++n_pinned;
        } else if (gtk_widget_has_css_class(ch, "orion-compact-tab")) {
            ++n_inactive;
        }
    }

    const int eff_avail = compute_compact_available_width(self);
    const int spacing = gtk_box_get_spacing(self->compact_strip_box);
    const int pinned_w = n_pinned * (COMPACT_PILL_HEIGHT + spacing) + (n_pinned > 0 ? 12 : 0);

    int active_w = 340;
    int inactive_w = 160;
    if (n_inactive == 0) {
        // Single tab: center cleanly within available space (NOT full-titlebar forced center)
        active_w = std::clamp(eff_avail - pinned_w - 8, 280, 620);
    } else {
        const int total_gaps = n_inactive * spacing + 4;
        const double active_share =
            (n_inactive == 1) ? 0.52 :
            (n_inactive == 2) ? 0.44 :
            (n_inactive <= 5) ? 0.38 : 0.32;
        const int max_active =
            (n_inactive == 1) ? 540 :
            (n_inactive == 2) ? 480 :
            (n_inactive <= 5) ? 420 : 380;
        active_w = std::clamp(static_cast<int>(std::lround(eff_avail * active_share)), 230, max_active);

        const int rem = std::max(0, eff_avail - pinned_w - active_w - total_gaps);
        const int per = rem / n_inactive;
        if (per > COMPACT_TAB_MAX_WIDTH) {
            inactive_w = COMPACT_TAB_MAX_WIDTH;
            const int leftover = rem - inactive_w * n_inactive;
            active_w = std::min(580, active_w + leftover);
        } else {
            inactive_w = std::clamp(per, COMPACT_TAB_MIN_WIDTH, COMPACT_TAB_MAX_WIDTH);
        }
    }

    const bool show_titles = (inactive_w >= COMPACT_TITLE_THRESHOLD);
    self->compact_active_width = active_w;
    self->compact_inactive_width = inactive_w;
    self->compact_show_titles = show_titles;

    // Center the single active pill within available space when only 1 tab is open;
    // fill edge-to-edge cleanly when multiple tabs are open.
    gtk_widget_set_halign(GTK_WIDGET(self->compact_strip_box),
        (n_inactive == 0 && n_pinned == 0) ? GTK_ALIGN_CENTER : GTK_ALIGN_FILL);

    if (self->compact_active_slot) {
        gtk_widget_set_size_request(GTK_WIDGET(self->compact_active_slot), active_w, -1);
    }

    for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(self->compact_strip_box));
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (!gtk_widget_has_css_class(ch, "orion-compact-tab")) continue;
        gtk_widget_set_size_request(ch, inactive_w, -1);
        if (show_titles) {
            gtk_widget_remove_css_class(ch, "compact-icon-only");
        } else {
            gtk_widget_add_css_class(ch, "compact-icon-only");
        }
        if (auto* refs = static_cast<CompactTabRowRefs*>(g_object_get_data(G_OBJECT(ch), "compact-tab-refs"))) {
            if (refs->title_label) {
                gtk_widget_set_visible(GTK_WIDGET(refs->title_label), show_titles);
            }
            if (GtkWidget* inner = gtk_overlay_get_child(GTK_OVERLAY(ch))) {
                gtk_widget_set_halign(inner, show_titles ? GTK_ALIGN_FILL : GTK_ALIGN_CENTER);
                gtk_widget_set_hexpand(inner, show_titles ? TRUE : FALSE);
            }
        }
    }
}

static void
tab_bar_rebuild_compact_strip(TabBar* self)
{
    if (!self->compact_address_widget || !self->compact_strip_box || !self->compact_active_slot) {
        return;
    }

    AdwTabView* cur_adw_view = self->tab_view ? orion_webview_tab_view_get_actual_view(self->tab_view) : nullptr;
    AdwTabPage* cur_selected_page = cur_adw_view ? adw_tab_view_get_selected_page(cur_adw_view) : nullptr;
    const bool same_selected_page = (cur_selected_page == self->compact_last_selected_page);
    self->compact_last_selected_page = cur_selected_page;

    MainWindow* root_win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    OrionAddressEntry* addr_entry = nullptr;
    if (root_win) {
        if (HeaderBar* hb = main_window_get_header_bar(root_win)) {
            if (GtkEntry* e = header_bar_get_address_entry(hb)) {
                if (ORION_IS_ADDRESS_ENTRY(e)) {
                    addr_entry = ORION_ADDRESS_ENTRY(e);
                }
            }
        }
    }
    const bool had_address_focus = addr_entry && orion_address_entry_has_focus(addr_entry);
    const bool was_address_editing = addr_entry && orion_address_entry_is_editing(addr_entry);
    std::string saved_addr_text;
    int saved_addr_pos = 0;
    int saved_sel_start = 0;
    int saved_sel_end = 0;
    bool had_addr_selection = false;
    if (same_selected_page && had_address_focus && was_address_editing) {
        const char* t = gtk_editable_get_text(GTK_EDITABLE(addr_entry));
        if (t) saved_addr_text = t;
        saved_addr_pos = gtk_editable_get_position(GTK_EDITABLE(addr_entry));
        had_addr_selection = gtk_editable_get_selection_bounds(
            GTK_EDITABLE(addr_entry), &saved_sel_start, &saved_sel_end) != FALSE;
    }

    // Detach compact_active_slot safely before clearing strip children
    if (GtkWidget* slot_parent = gtk_widget_get_parent(GTK_WIDGET(self->compact_active_slot))) {
        if (GTK_IS_BOX(slot_parent)) {
            gtk_box_remove(GTK_BOX(slot_parent), GTK_WIDGET(self->compact_active_slot));
        }
    }

    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self->compact_strip_box))) {
        gtk_box_remove(self->compact_strip_box, child);
    }

    if (!self->tab_view) {
        gtk_box_append(self->compact_strip_box, GTK_WIDGET(self->compact_active_slot));
        tab_bar_update_compact_widths(self);
        return;
    }

    AdwTabView* view = orion_webview_tab_view_get_actual_view(self->tab_view);
    if (!view) {
        gtk_box_append(self->compact_strip_box, GTK_WIDGET(self->compact_active_slot));
        tab_bar_update_compact_widths(self);
        return;
    }

    const int n_pages = adw_tab_view_get_n_pages(view);
    const int n_pinned = adw_tab_view_get_n_pinned_pages(view);
    AdwTabPage* selected_page = adw_tab_view_get_selected_page(view);

    if (self->compact_active_close_btn) {
        const bool can_close_active = (n_pages > 1) && selected_page && !adw_tab_page_get_pinned(selected_page);
        gtk_widget_set_visible(self->compact_active_close_btn, can_close_active);
    }

    // 1. Pinned tabs
    for (int i = 0; i < n_pinned; ++i) {
        AdwTabPage* page = adw_tab_view_get_nth_page(view, i);
        if (!page) continue;
        GtkWidget* pill = create_compact_tab_widget(self, page, true, page == selected_page);
        gtk_box_append(self->compact_strip_box, pill);
    }

    if (n_pinned > 0 && n_pages > n_pinned) {
        GtkWidget* psep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_widget_add_css_class(psep, "orion-compact-pinned-sep");
        gtk_widget_set_valign(psep, GTK_ALIGN_CENTER);
        gtk_box_append(self->compact_strip_box, psep);
    }

    // 2. Unpinned tabs with active tab slot inline at its exact tab-order index
    bool placed_active = false;
    const bool selected_is_pinned = selected_page && adw_tab_page_get_pinned(selected_page);
    if (selected_is_pinned) {
        gtk_box_append(self->compact_strip_box, GTK_WIDGET(self->compact_active_slot));
        placed_active = true;
    }

    for (int i = n_pinned; i < n_pages; ++i) {
        AdwTabPage* page = adw_tab_view_get_nth_page(view, i);
        if (!page) continue;

        if (page == selected_page) {
            gtk_box_append(self->compact_strip_box, GTK_WIDGET(self->compact_active_slot));
            placed_active = true;
        } else {
            GtkWidget* pill = create_compact_tab_widget(self, page, false, false);
            gtk_box_append(self->compact_strip_box, pill);
        }
    }

    if (!placed_active) {
        gtk_box_append(self->compact_strip_box, GTK_WIDGET(self->compact_active_slot));
    }

    tab_bar_update_compact_widths(self);

    if (self->compact_scroll_idle_id != 0) {
        g_source_remove(self->compact_scroll_idle_id);
    }
    self->compact_scroll_idle_id = g_idle_add(compact_scroll_active_into_view_idle, self);

    // Detaching compact_active_slot from compact_strip_box breaks GTK4's ancestor focus_child
    // chain even while GtkWindow::focus-widget still points to GtkText until the next layout pass.
    // Clear and re-grab focus so GTK4 rebuilds the focus_child chain cleanly.
    if (addr_entry && root_win && gtk_window_is_active(GTK_WINDOW(root_win))) {
        const bool wants_addr_focus =
            (self->tab_view && orion_webview_tab_view_wants_address_focus(self->tab_view)) ||
            main_window_is_initial_address_focus_pending(root_win);
        if (same_selected_page && had_address_focus) {
            gtk_window_set_focus(GTK_WINDOW(root_win), nullptr);
            if (was_address_editing && !saved_addr_text.empty()) {
                orion_address_entry_focus_and_type(addr_entry, saved_addr_text.c_str());
                if (had_addr_selection) {
                    gtk_editable_select_region(GTK_EDITABLE(addr_entry), saved_sel_start, saved_sel_end);
                } else {
                    gtk_editable_set_position(GTK_EDITABLE(addr_entry), saved_addr_pos);
                }
            } else {
                orion_address_entry_focus_and_select(addr_entry);
            }
        } else if (wants_addr_focus) {
            gtk_window_set_focus(GTK_WINDOW(root_win), nullptr);
            orion_address_entry_focus_and_select(addr_entry);
        }
    }
}

void
tab_bar_set_compact_address_widget(TabBar* self, GtkWidget* address_widget)
{
    g_return_if_fail(APP_IS_TAB_BAR(self));

    if (address_widget == self->compact_address_widget) {
        if (address_widget) {
            tab_bar_rebuild_compact_strip(self);
        }
        return;
    }

    tab_bar_stop_switch_pill_anim(self);
    self->has_last_selected_rect = false;
    self->has_compact_last_rect = false;

    // Detach previous widget if any
    if (self->compact_address_widget && self->compact_active_slot) {
        if (gtk_overlay_get_child(self->compact_active_slot) == self->compact_address_widget) {
            gtk_overlay_set_child(self->compact_active_slot, nullptr);
        }
        self->compact_address_widget = nullptr;
    }

    if (address_widget) {
        // Safely reparent address_widget into compact_active_slot
        g_object_ref(address_widget);
        if (GtkWidget* old_parent = gtk_widget_get_parent(address_widget)) {
            if (GTK_IS_BOX(old_parent)) {
                gtk_box_remove(GTK_BOX(old_parent), address_widget);
            } else if (GTK_IS_OVERLAY(old_parent)) {
                gtk_overlay_set_child(GTK_OVERLAY(old_parent), nullptr);
            } else {
                gtk_widget_unparent(address_widget);
            }
        }
        gtk_widget_set_hexpand(address_widget, TRUE);
        gtk_widget_set_halign(address_widget, GTK_ALIGN_FILL);
        gtk_widget_set_valign(address_widget, GTK_ALIGN_CENTER);
        gtk_widget_set_size_request(address_widget, -1, -1);
        gtk_widget_set_visible(address_widget, TRUE);
        gtk_overlay_set_child(self->compact_active_slot, address_widget);
        g_object_unref(address_widget);

        self->compact_address_widget = address_widget;

        gtk_widget_set_visible(GTK_WIDGET(self->pinned_view), FALSE);
        if (self->pinned_sep) gtk_widget_set_visible(self->pinned_sep, FALSE);
        gtk_widget_set_visible(GTK_WIDGET(self->unpinned_tabs_scrolled_window), FALSE);
        gtk_widget_set_visible(GTK_WIDGET(self->compact_scrolled_window), TRUE);

        tab_bar_connect_compact_signals(self);
        tab_bar_rebuild_compact_strip(self);
    } else {
        tab_bar_disconnect_compact_signals(self);
        if (self->compact_strip_box) {
            if (GtkWidget* slot_parent = gtk_widget_get_parent(GTK_WIDGET(self->compact_active_slot))) {
                if (GTK_IS_BOX(slot_parent)) {
                    gtk_box_remove(GTK_BOX(slot_parent), GTK_WIDGET(self->compact_active_slot));
                }
            }
            while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self->compact_strip_box))) {
                gtk_box_remove(self->compact_strip_box, child);
            }
        }
        gtk_widget_set_visible(GTK_WIDGET(self->compact_scrolled_window), FALSE);
        gtk_widget_set_visible(GTK_WIDGET(self->pinned_view), TRUE);
        gtk_widget_set_visible(GTK_WIDGET(self->unpinned_tabs_scrolled_window), TRUE);
    }
}

GtkWidget*
tab_bar_get_compact_address_widget(TabBar* self)
{
    g_return_val_if_fail(APP_IS_TAB_BAR(self), nullptr);
    return self->compact_address_widget;
}

void
tab_bar_detach_compact_address_widget(TabBar* self, GtkBox* dest_box)
{
    g_return_if_fail(APP_IS_TAB_BAR(self));
    GtkWidget* addr = self->compact_address_widget;
    if (!addr) return;
    g_object_ref(addr);
    tab_bar_set_compact_address_widget(self, nullptr);
    if (dest_box && !gtk_widget_get_parent(addr)) {
        gtk_box_append(dest_box, addr);
    }
    g_object_unref(addr);
}

static bool
tab_bar_is_dark(GtkWidget* widget)
{
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && GTK_IS_WIDGET(root) && gtk_widget_has_css_class(GTK_WIDGET(root), "orion-dark")) {
        return true;
    }
    AdwStyleManager* mgr = adw_style_manager_get_default();
    return mgr ? static_cast<bool>(adw_style_manager_get_dark(mgr)) : false;
}

static bool
tab_bar_get_selected_normal_rect(TabBar* tab_bar, GtkWidget* widget, graphene_rect_t* out_rect)
{
    if (!tab_bar || !tab_bar->unpinned_view || !out_rect) return false;
    for (GtkWidget* row = gtk_widget_get_first_child(GTK_WIDGET(tab_bar->unpinned_view));
         row != nullptr;
         row = gtk_widget_get_next_sibling(row))
    {
        if ((gtk_widget_get_state_flags(row) & GTK_STATE_FLAG_SELECTED) != 0) {
            graphene_rect_t r{};
            if (gtk_widget_compute_bounds(row, widget, &r) && r.size.width > 6.0f && r.size.height > 6.0f) {
                r.origin.x += 3.0f;
                r.size.width = std::max(8.0f, r.size.width - 6.0f);
                r.origin.y += 2.0f;
                r.size.height = std::max(8.0f, r.size.height - 4.0f);
                *out_rect = r;
                return true;
            }
            break;
        }
    }
    return false;
}

static void
tab_bar_snapshot_switch_highlight(
    TabBar* tab_bar,
    GtkWidget* widget,
    GtkSnapshot* snapshot,
    const graphene_point_t& scroller_origin)
{
    graphene_rect_t cur_rect{};
    const bool have_cur = tab_bar_get_selected_normal_rect(tab_bar, widget, &cur_rect);

    if (!tab_bar->switch_pill_active) {
        if (have_cur) {
            tab_bar->last_selected_rect = cur_rect;
            tab_bar->has_last_selected_rect = true;
        }
        return;
    }

    if (!have_cur) {
        return;
    }

    const float t = static_cast<float>(std::clamp(tab_bar->switch_pill_progress, 0.0, 1.0));
    const graphene_rect_t& from = tab_bar->switch_from_rect;

    graphene_rect_t pill_rect{};
    pill_rect.origin.x = from.origin.x + (cur_rect.origin.x - from.origin.x) * t;
    pill_rect.origin.y = from.origin.y + (cur_rect.origin.y - from.origin.y) * t;
    pill_rect.size.width = from.size.width + (cur_rect.size.width - from.size.width) * t;
    pill_rect.size.height = from.size.height + (cur_rect.size.height - from.size.height) * t;

    tab_bar->last_selected_rect = pill_rect;
    tab_bar->has_last_selected_rect = true;

    const float scroller_w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window)));
    const float scroller_h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window)));
    const graphene_rect_t clip_rect = GRAPHENE_RECT_INIT(scroller_origin.x, scroller_origin.y, scroller_w, scroller_h);

    const bool dark = tab_bar_is_dark(widget);
    const GdkRGBA fill = dark
        ? GdkRGBA{ 1.0f, 1.0f, 1.0f, 0.14f }
        : GdkRGBA{ 0.0f, 0.0f, 0.0f, 0.088f };
    const GdkRGBA rim = dark
        ? GdkRGBA{ 1.0f, 1.0f, 1.0f, 0.13f }
        : GdkRGBA{ 0.0f, 0.0f, 0.0f, 0.055f };

    const float radius = std::min(pill_rect.size.height * 0.5f, 9.0f);
    GskRoundedRect rounded{};
    gsk_rounded_rect_init_from_rect(&rounded, &pill_rect, radius);

    gtk_snapshot_push_clip(snapshot, &clip_rect);
    gtk_snapshot_push_rounded_clip(snapshot, &rounded);
    gtk_snapshot_append_color(snapshot, &fill, &pill_rect);
    gtk_snapshot_pop(snapshot);
    const float widths[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    const GdkRGBA colors[4] = { rim, rim, rim, rim };
    gtk_snapshot_append_border(snapshot, &rounded, widths, colors);
    gtk_snapshot_pop(snapshot);
}

static void
tab_bar_snapshot_compact_switch_highlight(TabBar* tab_bar, GtkWidget* widget, GtkSnapshot* snapshot)
{
    if (!tab_bar || !tab_bar->compact_active_slot) return;

    graphene_rect_t cur_rect{};
    const bool have_cur =
        gtk_widget_get_mapped(GTK_WIDGET(tab_bar->compact_active_slot)) &&
        gtk_widget_compute_bounds(GTK_WIDGET(tab_bar->compact_active_slot), widget, &cur_rect) &&
        cur_rect.size.width > 8.0f && cur_rect.size.height > 8.0f;

    if (tab_bar->compact_switch_pending && have_cur) {
        tab_bar->compact_switch_pending = false;
        if (std::abs(cur_rect.origin.x - tab_bar->compact_from_rect.origin.x) > 2.0f ||
            std::abs(cur_rect.size.width - tab_bar->compact_from_rect.size.width) > 2.0f)
        {
            if (gtk_widget_is_drawable(widget) && adw_get_enable_animations(widget)) {
                tab_bar_start_switch_pill_anim(tab_bar, tab_bar->compact_from_rect);
            }
        }
    }

    if (!tab_bar->switch_pill_active) {
        if (have_cur) {
            tab_bar->compact_last_rect = cur_rect;
            tab_bar->has_compact_last_rect = true;
        }
        return;
    }

    if (!have_cur) return;

    const float t = static_cast<float>(std::clamp(tab_bar->switch_pill_progress, 0.0, 1.0));
    const graphene_rect_t& from = tab_bar->switch_from_rect;

    graphene_rect_t pill_rect{};
    pill_rect.origin.x = from.origin.x + (cur_rect.origin.x - from.origin.x) * t;
    pill_rect.origin.y = cur_rect.origin.y;
    pill_rect.size.width = from.size.width + (cur_rect.size.width - from.size.width) * t;
    pill_rect.size.height = cur_rect.size.height;

    tab_bar->compact_last_rect = pill_rect;
    tab_bar->has_compact_last_rect = true;

    const float bar_w = static_cast<float>(gtk_widget_get_width(widget));
    const float bar_h = static_cast<float>(gtk_widget_get_height(widget));
    const graphene_rect_t clip_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, bar_w, bar_h);

    const bool dark = tab_bar_is_dark(widget);
    const GdkRGBA fill = dark
        ? GdkRGBA{ 1.0f, 1.0f, 1.0f, 0.13f }
        : GdkRGBA{ 1.0f, 1.0f, 1.0f, 1.0f };
    const GdkRGBA rim = dark
        ? GdkRGBA{ 1.0f, 1.0f, 1.0f, 0.18f }
        : GdkRGBA{ 0.0f, 0.0f, 0.0f, 0.14f };

    const float radius = pill_rect.size.height * 0.5f;
    GskRoundedRect rounded{};
    gsk_rounded_rect_init_from_rect(&rounded, &pill_rect, radius);

    gtk_snapshot_push_clip(snapshot, &clip_rect);
    if (!dark) {
        const GdkRGBA shadow = { 0.0f, 0.0f, 0.0f, 0.06f };
        gtk_snapshot_append_outset_shadow(snapshot, &rounded, &shadow, 0.0f, 1.0f, 0.0f, 3.0f);
    }
    gtk_snapshot_push_rounded_clip(snapshot, &rounded);
    gtk_snapshot_append_color(snapshot, &fill, &pill_rect);
    gtk_snapshot_pop(snapshot);
    const float widths[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    const GdkRGBA colors[4] = { rim, rim, rim, rim };
    gtk_snapshot_append_border(snapshot, &rounded, widths, colors);
    gtk_snapshot_pop(snapshot);
}

static void
tab_bar_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    TabBar* tab_bar = APP_TAB_BAR(widget);

    // Safari Compact Tabs mode: snapshot the unified compact strip directly
    if (tab_bar->compact_address_widget && tab_bar->compact_scrolled_window) {
        const int compact_w = compute_compact_available_width(tab_bar);
        if (compact_w > 0 && std::abs(compact_w - tab_bar->prev_compact_strip_width) >= 2) {
            tab_bar->prev_compact_strip_width = compact_w;
            orion::gtk::WeakRefWrapper tab_bar_weak(tab_bar);
            global_core_api->async([tab_bar_weak]{
                auto strong = tab_bar_weak.lock();
                if (!strong) return;
                tab_bar_update_compact_widths(APP_TAB_BAR(strong.get()));
            });
        }

        tab_bar_snapshot_compact_switch_highlight(tab_bar, widget, snapshot);

        GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(tab_bar->compact_scrolled_window);
        const double val = hadj ? gtk_adjustment_get_value(hadj) : 0.0;
        const double lower = hadj ? gtk_adjustment_get_lower(hadj) : 0.0;
        const double upper = hadj ? gtk_adjustment_get_upper(hadj) : 0.0;
        const double page_size = hadj ? gtk_adjustment_get_page_size(hadj) : 0.0;
        const bool fade_left = (val > lower + 0.5);
        const bool fade_right = (val < upper - page_size - 0.5);

        if (!fade_left && !fade_right) {
            gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->compact_scrolled_window), snapshot);
            return;
        }

        const graphene_rect_t bounds = GRAPHENE_RECT_INIT(
            0.0f, 0.0f,
            static_cast<float>(gtk_widget_get_width(widget)),
            static_cast<float>(gtk_widget_get_height(widget)));
        GskColorStop stops[4];
        gsize n_stops = 0;
        if (fade_left && fade_right) {
            stops[0] = { 0.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            stops[1] = { 0.035f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[2] = { 0.965f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[3] = { 1.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            n_stops = 4;
        } else if (fade_left) {
            stops[0] = { 0.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            stops[1] = { 0.035f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[2] = { 1.00f,  { 1.0f, 1.0f, 1.0f, 1.0f } };
            n_stops = 3;
        } else {
            stops[0] = { 0.00f,  { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[1] = { 0.965f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[2] = { 1.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            n_stops = 3;
        }
        if (g_strcmp0(g_getenv("GSK_RENDERER"), "cairo") == 0) {
            gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->compact_scrolled_window), snapshot);
            return;
        }
        const float mid_y = bounds.size.height * 0.5f;
        const graphene_point_t p0 = GRAPHENE_POINT_INIT(0.0f, mid_y);
        const graphene_point_t p1 = GRAPHENE_POINT_INIT(bounds.size.width, mid_y);
        gtk_snapshot_push_mask(snapshot, GSK_MASK_MODE_ALPHA);
        gtk_snapshot_append_linear_gradient(snapshot, &bounds, &p0, &p1, stops, n_stops);
        gtk_snapshot_pop(snapshot);
        gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->compact_scrolled_window), snapshot);
        gtk_snapshot_pop(snapshot);
        return;
    }

    int unpinned_tab_list_width = gtk_widget_get_width(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window));
    if(tab_bar->prev_unpinned_tab_list_width != unpinned_tab_list_width)
    {
        orion::gtk::WeakRefWrapper tab_bar_weak(tab_bar);
        global_core_api->async([tab_bar_weak]{
            auto tab_bar_strong = tab_bar_weak.lock();
            if(!tab_bar_strong) return;

            TabBar* tab_bar = APP_TAB_BAR(tab_bar_strong.get());
            tab_bar_update_tab_width(tab_bar);
        });        
        tab_bar->prev_unpinned_tab_list_width = unpinned_tab_list_width;
    }
    //GTK_WIDGET_CLASS(tab_bar_parent_class)->snapshot(widget, snapshot);


    graphene_rect_t bounds{};
    graphene_point_t next_origin{};
    for(GtkWidget* child = gtk_widget_get_first_child(widget); GTK_IS_WIDGET(child); child = gtk_widget_get_next_sibling(child))
    {
        if(!GTK_IS_SCROLLED_WINDOW(child)) 
        {
            gtk_widget_snapshot_child(widget, child, snapshot);
            next_origin.x += gtk_widget_get_width(child) + gtk_box_get_spacing(GTK_BOX(widget));
        }
        else
        {
            break;
        }
    }

    tab_bar_snapshot_switch_highlight(tab_bar, widget, snapshot, next_origin);
    tab_bar_snapshot_swipe_highlight(tab_bar, widget, snapshot, next_origin);
    GtkAdjustment* adjustment = gtk_scrolled_window_get_hadjustment(tab_bar->unpinned_tabs_scrolled_window);
    const double val = adjustment ? gtk_adjustment_get_value(adjustment) : 0.0;
    const double lower = adjustment ? gtk_adjustment_get_lower(adjustment) : 0.0;
    const double upper = adjustment ? gtk_adjustment_get_upper(adjustment) : 0.0;
    const double page_size = adjustment ? gtk_adjustment_get_page_size(adjustment) : 0.0;

    const bool fade_left = (val > lower + 0.5);
    const bool fade_right = (val < upper - page_size - 0.5);

    if (!fade_left && !fade_right)
    {
        gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window), snapshot);
        return;
    }

    if(gtk_widget_compute_bounds(widget, GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window), &bounds))
    {
        //NOTE: these are calculated manually because the box based nature of this widget class causes compute bounds to fail
        bounds.origin = next_origin;
        bounds.size.width = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window)));

        GskColorStop stops[4];
        gsize n_stops = 0;
        if (fade_left && fade_right)
        {
            stops[0] = { 0.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            stops[1] = { 0.035f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[2] = { 0.965f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[3] = { 1.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            n_stops = 4;
        }
        else if (fade_left)
        {
            stops[0] = { 0.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            stops[1] = { 0.035f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[2] = { 1.00f,  { 1.0f, 1.0f, 1.0f, 1.0f } };
            n_stops = 3;
        }
        else
        {
            stops[0] = { 0.00f,  { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[1] = { 0.965f, { 1.0f, 1.0f, 1.0f, 1.0f } };
            stops[2] = { 1.00f,  { 1.0f, 1.0f, 1.0f, 0.0f } };
            n_stops = 3;
        }

        if (g_strcmp0(g_getenv("GSK_RENDERER"), "cairo") == 0)
        {
            gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window), snapshot);
            return;
        }

        const float mid_y = bounds.origin.y + bounds.size.height * 0.5f;
        const graphene_point_t start = GRAPHENE_POINT_INIT(bounds.origin.x, mid_y);
        const graphene_point_t end = GRAPHENE_POINT_INIT(bounds.origin.x + bounds.size.width, mid_y);

        gtk_snapshot_push_mask(snapshot, GSK_MASK_MODE_ALPHA);
        gtk_snapshot_append_linear_gradient(snapshot, &bounds, &start, &end, stops, n_stops);
        gtk_snapshot_pop(snapshot);
        gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window), snapshot);
        gtk_snapshot_pop(snapshot);
    }
    else
    {
        gtk_widget_snapshot_child(widget, GTK_WIDGET(tab_bar->unpinned_tabs_scrolled_window), snapshot);
    }
}


static void
tab_bar_map(GtkWidget* widget)
{
    TabBar* tab_bar = APP_TAB_BAR(widget);
    GTK_WIDGET_CLASS(tab_bar_parent_class)->map(widget);
    tab_bar_scroll_to_selection(tab_bar);
}

static void
tab_bar_root(GtkWidget* widget)
{
    TabBar* tab_bar = APP_TAB_BAR(widget);
    GTK_WIDGET_CLASS(tab_bar_parent_class)->root(widget);
    
    g_clear_pointer(&tab_bar->show_favicons_setting_binding, g_binding_unbind);
    g_clear_pointer(&tab_bar->show_titles_setting_binding, g_binding_unbind);
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(widget));
    auto transform_to = [](GBinding* binding, const GValue* from, GValue* to, gpointer data){
        g_value_set_boolean(to, g_variant_get_boolean(g_value_get_variant(from)));
        return 1;
    };
    // ? Could be error
    GAction* setting = g_action_map_lookup_action(G_ACTION_MAP(win), "show-favicons-inside-tabs");
    tab_bar->show_favicons_setting_binding = g_object_bind_property_full(setting, "state", tab_bar, "show-favicons", G_BINDING_SYNC_CREATE, transform_to, NULL, NULL, NULL);
    setting = g_action_map_lookup_action(G_ACTION_MAP(win), "always-show-website-titles-in-tabs");
    tab_bar->show_titles_setting_binding = g_object_bind_property_full(setting, "state", tab_bar, "always-show-titles-setting", G_BINDING_SYNC_CREATE, transform_to, NULL, NULL, NULL);
}

struct point_double {
    double x;
    double y;
};

static void
on_tab_drag_source_gesture_begin(GtkGesture* self, GdkEventSequence* sequence, gpointer user_data)
{
    point_double* start = g_new0(point_double, 1);
    if(gtk_gesture_get_point(self, NULL, &start->x, &start->y))
    {
        g_object_set_data_full(G_OBJECT(self), "start-point", start, [](gpointer data){ 
            g_free(data); 
        });
    }
    else
    {
        g_free(start);
    }
}

static void
on_tab_drag_source_gesture_end(GtkGesture* self, GdkEventSequence* sequence, gpointer user_data)
{
    g_object_set_data_full(G_OBJECT(self), "start-point", NULL, [](gpointer data){ g_free(data); });
}

static void
on_tab_drag_source_gesture_update(GtkGesture* self, GdkEventSequence* sequence, gpointer user_data)
{
    point_double* start = static_cast<point_double*>(g_object_get_data(G_OBJECT(self), "start-point"));
    if(!start) return;

    point_double end;
    gtk_gesture_get_point(self, NULL, &end.x, &end.y);

    int drag_threshold;
    GdkDisplay* display = gtk_widget_get_display(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(self)));
    GtkSettings* settings = gtk_settings_get_for_display(display);
    g_object_get(settings, "gtk-dnd-drag-threshold", &drag_threshold, NULL);


    if((ABS(end.x - start->x) > drag_threshold) || (ABS(end.y - start->y) > drag_threshold))
    {
        gtk_gesture_set_state(self, GTK_EVENT_SEQUENCE_CLAIMED);
    }
}

static char*
id_to_string(GtkListItem* item, int64_t id)
{
    return g_strdup_printf("%ld", id);
}

static char*
double_to_string(GtkListItem* item, double val)
{
    return g_strdup_printf("%lf", val);
}

static float
bool_to_opacity(GtkListItem* item, gboolean value)
{
    return value?1:0;
}

static gboolean
get_is_tab_debug_info_visible()
{
#if ENABLE_TAB_DEBUG_INFO
    return TRUE;
#else
    return FALSE;
#endif
}

static void
tab_bar_class_init(TabBarClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = tab_bar_dispose;
    //object_class->finalize = tab_bar_finalize;

    object_class->set_property = tab_bar_set_property;
    object_class->get_property = tab_bar_get_property;

    obj_properties[PROP_TAB_VIEW] = g_param_spec_object("tab-view", "tab-view", NULL, ORION_WEBVIEW_TAB_VIEW_TYPE,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_TAB_WIDTH] = g_param_spec_int("tab-width", "tab-width", NULL, std::min(MIN_FAVICON_SIZE, MIN_TITLE_WIDTH), G_MAXINT, NORMAL_TAB_MAX_WIDTH,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_SHOW_FAVICONS] = g_param_spec_boolean("show-favicons", "show-favicons", NULL, false,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_ALWAYS_SHOW_TITLES_SETTING] = g_param_spec_boolean("always-show-titles-setting", "always-show-titles-setting", NULL, false,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_SHOW_TITLES] = g_param_spec_boolean("show-titles", "show-titles", NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    g_object_class_install_properties(object_class, N_PROPS, obj_properties);

    

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->snapshot = tab_bar_snapshot;
    widget_class->map = tab_bar_map;
    widget_class->root = tab_bar_root;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/main_window/header/tab_bar.ui");
    gtk_widget_class_bind_template_child(widget_class, TabBar, pinned_view);
    gtk_widget_class_bind_template_child(widget_class, TabBar, pinned_sep);
    gtk_widget_class_bind_template_child(widget_class, TabBar, unpinned_view);
    gtk_widget_class_bind_template_child(widget_class, TabBar, unpinned_tabs_scrolled_window);
    gtk_widget_class_bind_template_child(widget_class, TabBar, compact_scrolled_window);
    gtk_widget_class_bind_template_child(widget_class, TabBar, compact_strip_box);
    gtk_widget_class_bind_template_callback(widget_class, int64_target_from_id);
    gtk_widget_class_bind_template_callback(widget_class, tab_debug_info);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_secondary_released);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_secondary_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_middle_released);
    gtk_widget_class_bind_template_callback(widget_class, is_audio_indicator_visible);
    gtk_widget_class_bind_template_callback(widget_class, audio_indicator_icon_name);
    gtk_widget_class_bind_template_callback(widget_class, audio_indicator_tooltip);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_audio_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_middle_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_event_controller_scroll_scroll);
    gtk_widget_class_bind_template_callback(widget_class, invert_bool);
    gtk_widget_class_bind_template_callback(widget_class, get_uri_authority);
    gtk_widget_class_bind_template_callback(widget_class, on_preview_picture_map);
    gtk_widget_class_bind_template_callback(widget_class, get_tab_bar);
    gtk_widget_class_bind_template_callback(widget_class, get_models_have_items);
    gtk_widget_class_bind_template_callback(widget_class, preview_popover_bind_to_setting);
    gtk_widget_class_bind_template_callback(widget_class, on_preview_event_controller_enter);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drag_source_prepare);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drag_source_drag_begin);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drag_source_drag_end);
    gtk_widget_class_bind_template_callback(widget_class, on_pinned_tab_drop_target_drop);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drag_source_prepare);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drag_source_drag_begin);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drag_source_drag_end);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drag_source_gesture_begin);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drag_source_gesture_end);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drag_source_gesture_update);
    gtk_widget_class_bind_template_callback(widget_class, on_unpinned_tab_drop_target_drop);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drop_target_motion);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_drop_target_leave);
    gtk_widget_class_bind_template_callback(widget_class, on_tab_state_flags_changed);
    gtk_widget_class_bind_template_callback(widget_class, id_to_string);
    gtk_widget_class_bind_template_callback(widget_class, double_to_string);
    gtk_widget_class_bind_template_callback(widget_class, bool_to_opacity);
    gtk_widget_class_bind_template_callback(widget_class, get_is_tab_debug_info_visible);
}
