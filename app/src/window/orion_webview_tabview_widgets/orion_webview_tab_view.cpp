#define ENABLE_VERBOSE_LOGS 0

#include <gtk/gtk.h>
#include <gio/gio.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <list>
#include <vector>

#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/settings.h>
#include <common/src/defer.h>
#include <common/src/uri.h>
#include <common/src/time_util.h>

#include "app.h"

#include "util/ref_util.h"
#include "util/menu_util.h"
#include "util/tab_context_menu.h"
#include "util/action_util.h"
#include "util/power_efficiency.h"

#include "data_item/back_forward_list.h"

#include "orion_webview_tab_view.h"
#include "orion_webview_tab_content.h"
#include "orion_webview_tab_container.h"
#include "orion_address_entry.h"

#include "window/main_window/main_window.h"
#include "window/main_window/tab_anim_box.h"
#include "window/main_menu/main_menu.h"

namespace {
    struct CppWrapper {
        std::optional<orion::ObserverId> tabs_change_observer;
        orion::ObserverId windows_change_observer;
        std::vector<UNIQUE_PTR(GBinding, g_binding_unbind)> page_property_bindings;
        std::string title;
        orion::Uri uri;
        orion::gtk::WeakRefWrapper prev_selected_page_child_weak = orion::gtk::WeakRefWrapper(NULL);
        orion::TabId id_to_select = orion::TabId(0);
        orion::TabId id_to_focus_address = orion::TabId(0);
        orion::TabId protect_address_focus_tab_id = orion::TabId(0);
        orion::TabId id_to_focus_content = orion::TabId(0);
        orion::TabId last_focused_address_tab_id = orion::TabId(0);
        orion::TabId last_flushed_selected_tab_id = orion::TabId(0);
        orion::TabId pending_unsuspend_tab_id = orion::TabId(0);
        int pending_create_tab_focus_address_count = 0;
        int pending_create_tab_focus_content_count = 0;
    };
}

struct _OrionWebviewTabView
{
	AdwBin parent;

    //the actual tab view, here as a child because tab view is not derivable
    AdwTabView* tab_view;

    GtkButton* back_button;
    GtkButton* forward_button;
    GtkButton* reload_button;


    const char* title;

    //actions to go forward and backwards
    
    gulong notify_window_id_handler_id;

    //signals that next tab moved into/in this tab view should be moved along with its children
    bool move_children_to_parent = false;
    bool group_next_tab_with_existing = false;
    bool is_tab_group = false;
    bool is_readerable = false;
    bool reader_mode_enabled = false;

    //aggregate audio state across every tab in this view, kept live via per-container notify listeners
    bool any_tab_playing_audio = false;
    bool any_tab_playing_audio_unmuted = false;

    guint sync_selected_page_timer_id = 0;
    guint focus_address_fallback_timer_id = 0;
    bool disposing = false;

    CppWrapper cpp_data;
};

enum {
    PROP_0,
    PROP_IS_TAB_GROUP,
    PROP_TITLE,
    PROP_URI,
    PROP_IS_READERABLE,
    PROP_READER_MODE_ENABLED,
    PROP_CAN_GO_BACK,
    PROP_CAN_GO_FORWARD,
    PROP_ANY_TAB_PLAYING_AUDIO,
    PROP_ANY_TAB_PLAYING_AUDIO_UNMUTED,
    PROP_TLS_STATUS,
    PROP_BACK_LIST,
    PROP_FORWARD_LIST,
    N_PROPS,
};

static GParamSpec* obj_properties[N_PROPS];

// We derive from AdwBin because AdwTabView is final and cannot be derived from.
G_DEFINE_TYPE(OrionWebviewTabView, orion_webview_tab_view, ADW_TYPE_BIN)

// Predeclarations of private methods
static void
sync_selected_page_to_backend(AdwTabView* view, GParamSpec* pspec, gpointer user_data);
static void
flush_selected_page_to_backend(OrionWebviewTabView* orion_view);

void orion_webview_schedule_coalesced_heap_trim();

static gint64
boottime_us()
{
#if defined(CLOCK_BOOTTIME)
    struct timespec ts{};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
    {
        return static_cast<gint64>(ts.tv_sec) * G_USEC_PER_SEC +
            static_cast<gint64>(ts.tv_nsec / 1000);
    }
#endif
    return g_get_monotonic_time();
}

void
orion_webview_tab_view_schedule_heap_trim(OrionWebviewTabView* view)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));
    orion_webview_schedule_coalesced_heap_trim();
}

static void
schedule_heap_trim_for_adw_tab_view(AdwTabView* tab_view)
{
    if (!tab_view) return;
    GtkWidget* ancestor = gtk_widget_get_ancestor(GTK_WIDGET(tab_view), ORION_WEBVIEW_TAB_VIEW_TYPE);
    if (ancestor)
    {
        orion_webview_tab_view_schedule_heap_trim(ORION_WEBVIEW_TAB_VIEW(ancestor));
    }
}

static bool
is_system_memory_pressure_high()
{
    FILE* fp = std::fopen("/proc/meminfo", "r");
    if (!fp) return false;

    unsigned long long mem_total_kb = 0;
    unsigned long long mem_available_kb = 0;
    char line[256];
    while (std::fgets(line, sizeof(line), fp))
    {
        if (mem_total_kb == 0 && std::strncmp(line, "MemTotal:", 9) == 0)
        {
            std::sscanf(line + 9, "%llu", &mem_total_kb);
        }
        else if (mem_available_kb == 0 && std::strncmp(line, "MemAvailable:", 13) == 0)
        {
            std::sscanf(line + 13, "%llu", &mem_available_kb);
        }
        if (mem_total_kb > 0 && mem_available_kb > 0)
        {
            break;
        }
    }
    std::fclose(fp);

    if (mem_total_kb == 0) return false;
    return (static_cast<double>(mem_available_kb) / static_cast<double>(mem_total_kb)) < 0.20;
}

static bool
is_page_eligible_for_background_sleep(AdwTabView* tab_view, AdwTabPage* page, OrionWebviewTabContent** out_content)
{
    if (!tab_view || !page) return false;
    if (adw_tab_page_get_pinned(page)) return false;

    GtkWidget* child = adw_tab_page_get_child(page);
    if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) return false;
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(child));
    if (!content) return false;
    if (orion_webview_tab_content_get_is_suspended(content)) return false;

    const bool on_custom_widget = orion_webview_tab_content_is_on_custom_widget(content) != FALSE;
    // Only exempt the selected tab when its tab view is actively visible and mapped
    // AND the tab is showing its live WebView; hidden Spaces should sleep their selected tab too,
    // and tabs showing Start Page (is_on_custom_widget == true) with a hidden live content_webview
    // behind it are eligible to suspend that hidden WebKitWebView without disturbing Start Page.
    const bool tab_view_shown = gtk_widget_get_visible(GTK_WIDGET(tab_view)) &&
        gtk_widget_get_mapped(GTK_WIDGET(tab_view));
    if (!on_custom_widget && tab_view_shown && adw_tab_view_get_selected_page(tab_view) == page) return false;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (!orion_webview_tab_content_get_webview(content)) return false;
#else
    if (on_custom_widget) return false;
#endif
    if (orion_webview_tab_content_get_is_playing_audio(content) && !orion_webview_tab_content_get_is_muted(content))
        return false;
    if (orion_webview_tab_content_get_is_capturing_media(content) ||
        orion_webview_tab_content_get_is_capturing_camera(content) ||
        orion_webview_tab_content_get_is_capturing_microphone(content) ||
        orion_webview_tab_content_get_is_capturing_display(content))
        return false;

    if (out_content) *out_content = content;
    return true;
}

static void reschedule_idle_tab_sweep();

bool
orion_webview_tab_view_has_sleepable_inactive_tabs(OrionWebviewTabView* view)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view), false);
    if (!view->tab_view) return false;

    const int n_pages = adw_tab_view_get_n_pages(view->tab_view);
    for (int i = 0; i < n_pages; ++i)
    {
        AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
        if (is_page_eligible_for_background_sleep(view->tab_view, page, nullptr))
        {
            return true;
        }
    }
    return false;
}

int
orion_webview_tab_view_sleep_inactive_tabs(OrionWebviewTabView* view)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view), 0);
    if (!view->tab_view) return 0;

    int suspended_count = 0;
    const int n_pages = adw_tab_view_get_n_pages(view->tab_view);
    for (int i = 0; i < n_pages; ++i)
    {
        AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
        OrionWebviewTabContent* content = nullptr;
        if (!is_page_eligible_for_background_sleep(view->tab_view, page, &content)) continue;
        orion_webview_tab_content_suspend_webview(content);
        ++suspended_count;
    }
    if (suspended_count > 0)
    {
        reschedule_idle_tab_sweep();
    }
    return suspended_count;
}

static std::vector<OrionWebviewTabView*>&
registered_idle_sweep_views()
{
    static auto* views = new std::vector<OrionWebviewTabView*>();
    return *views;
}

static guint g_idle_sweep_timer_id = 0;
static cirrus::power::ListenerId g_idle_sweep_power_listener_id = 0;
static cirrus::power::ListenerId g_idle_sweep_resume_listener_id = 0;
static GMemoryMonitor* g_idle_sweep_memory_monitor = nullptr;
static gulong g_idle_sweep_memory_signal_id = 0;

static void
run_idle_tab_discard_sweep(bool force_high_pressure)
{
    auto& views = registered_idle_sweep_views();
    if (views.empty())
    {
        reschedule_idle_tab_sweep();
        return;
    }

    bool any_sleepable = false;
    for (OrionWebviewTabView* view : views)
    {
        if (view && !view->disposing && orion_webview_tab_view_has_sleepable_inactive_tabs(view))
        {
            any_sleepable = true;
            break;
        }
    }
    if (!any_sleepable)
    {
        reschedule_idle_tab_sweep();
        return;
    }

    // Read /proc/meminfo and power state ONCE per process-wide sweep across all Spaces.
    const bool high_pressure = force_high_pressure || is_system_memory_pressure_high();
    const cirrus::power::PowerState power_state = cirrus::power::current_state();
    const gint64 now_us = boottime_us();

    int total_discarded = 0;
    const std::vector<OrionWebviewTabView*> snapshot = views;
    for (OrionWebviewTabView* view : snapshot)
    {
        if (!view || view->disposing || !view->tab_view) continue;

        const bool hidden_space = !gtk_widget_get_visible(GTK_WIDGET(view));
        const int threshold_min = cirrus::power::compute_idle_tab_discard_minutes(
            power_state, high_pressure, hidden_space);
        const gint64 threshold_us = static_cast<gint64>(threshold_min) * 60LL * G_USEC_PER_SEC;

        const int n_pages = adw_tab_view_get_n_pages(view->tab_view);
        for (int i = 0; i < n_pages; ++i)
        {
            AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
            OrionWebviewTabContent* content = nullptr;
            if (!is_page_eligible_for_background_sleep(view->tab_view, page, &content)) continue;

            const gint64 last_active_us = orion_webview_tab_content_get_last_active_monotonic_us(content);
            if (last_active_us > 0 && (now_us - last_active_us) >= threshold_us)
            {
                orion_webview_tab_content_suspend_webview_idle(content);
                ++total_discarded;
            }
        }
    }

    if (total_discarded > 0)
    {
        orion::log_debug(
            "run_idle_tab_discard_sweep: discarded %d idle background tab(s) (high_pressure=%d, forced=%d)",
            total_discarded, high_pressure ? 1 : 0, force_high_pressure ? 1 : 0);
    }

    reschedule_idle_tab_sweep();
}

static gboolean
on_coalesced_idle_sweep_tick(gpointer /*user_data*/)
{
    g_idle_sweep_timer_id = 0;
    run_idle_tab_discard_sweep(/*force_high_pressure=*/false);
    return G_SOURCE_REMOVE;
}

static void
on_idle_sweep_low_memory_warning(
    GMemoryMonitor* /*monitor*/,
    GMemoryMonitorWarningLevel /*level*/,
    gpointer /*user_data*/)
{
    run_idle_tab_discard_sweep(/*force_high_pressure=*/true);
}

static void
reschedule_idle_tab_sweep()
{
    if (g_idle_sweep_timer_id != 0)
    {
        g_source_remove(g_idle_sweep_timer_id);
        g_idle_sweep_timer_id = 0;
    }

    auto& views = registered_idle_sweep_views();
    if (views.empty())
    {
        return;
    }

    bool has_eligible = false;
    bool checked_mem_pressure = false;
    bool high_pressure = false;
    const cirrus::power::PowerState power_state = cirrus::power::current_state();
    const gint64 now_us = boottime_us();
    gint64 min_remaining_us = std::numeric_limits<gint64>::max();

    for (OrionWebviewTabView* view : views)
    {
        if (!view || view->disposing || !view->tab_view) continue;

        const bool hidden_space = !gtk_widget_get_visible(GTK_WIDGET(view));
        const int n_pages = adw_tab_view_get_n_pages(view->tab_view);
        for (int i = 0; i < n_pages; ++i)
        {
            AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
            OrionWebviewTabContent* content = nullptr;
            if (!is_page_eligible_for_background_sleep(view->tab_view, page, &content)) continue;

            if (!checked_mem_pressure)
            {
                high_pressure = is_system_memory_pressure_high();
                checked_mem_pressure = true;
            }
            const int threshold_min = cirrus::power::compute_idle_tab_discard_minutes(
                power_state, high_pressure, hidden_space);
            const gint64 threshold_us = static_cast<gint64>(threshold_min) * 60LL * G_USEC_PER_SEC;
            const gint64 last_active_us = orion_webview_tab_content_get_last_active_monotonic_us(content);
            gint64 remaining_us = threshold_us;
            if (last_active_us > 0)
            {
                const gint64 elapsed_us = std::max<gint64>(0, now_us - last_active_us);
                remaining_us = std::max<gint64>(0, threshold_us - elapsed_us);
            }
            min_remaining_us = std::min(min_remaining_us, remaining_us);
            has_eligible = true;
        }
    }

    // Zero eligible background tabs across all windows -> leave timer disarmed (0.0 wakeups/sec).
    if (!has_eligible)
    {
        return;
    }

    const gint64 remaining_sec = (min_remaining_us + G_USEC_PER_SEC - 1) / G_USEC_PER_SEC;
    const guint next_sec = static_cast<guint>(std::clamp<gint64>(remaining_sec, 15LL, 600LL));
    g_idle_sweep_timer_id = g_timeout_add_seconds_full(
        G_PRIORITY_LOW, next_sec, on_coalesced_idle_sweep_tick, nullptr, nullptr);
}

void
orion_webview_tab_view_reschedule_idle_sweep()
{
    reschedule_idle_tab_sweep();
}

static void
register_tab_view_for_idle_sweep(OrionWebviewTabView* view)
{
    auto& views = registered_idle_sweep_views();
    if (std::find(views.begin(), views.end(), view) == views.end())
    {
        views.push_back(view);
    }

    if (g_idle_sweep_power_listener_id == 0)
    {
        g_idle_sweep_power_listener_id = cirrus::power::subscribe(
            [](const cirrus::power::PowerState& /*state*/) {
                reschedule_idle_tab_sweep();
            });
    }
    if (g_idle_sweep_resume_listener_id == 0)
    {
        g_idle_sweep_resume_listener_id = cirrus::power::subscribe_resume(
            []() {
                run_idle_tab_discard_sweep(/*force_high_pressure=*/false);
            });
    }
    if (!g_idle_sweep_memory_monitor)
    {
        g_idle_sweep_memory_monitor = g_memory_monitor_dup_default();
        if (g_idle_sweep_memory_monitor)
        {
            g_idle_sweep_memory_signal_id = g_signal_connect(
                g_idle_sweep_memory_monitor,
                "low-memory-warning",
                G_CALLBACK(on_idle_sweep_low_memory_warning),
                nullptr);
        }
    }

    reschedule_idle_tab_sweep();
}

static void
unregister_tab_view_for_idle_sweep(OrionWebviewTabView* view)
{
    auto& views = registered_idle_sweep_views();
    std::erase(views, view);
    if (views.empty())
    {
        if (g_idle_sweep_timer_id != 0)
        {
            g_source_remove(g_idle_sweep_timer_id);
            g_idle_sweep_timer_id = 0;
        }
        if (g_idle_sweep_power_listener_id != 0)
        {
            cirrus::power::unsubscribe(g_idle_sweep_power_listener_id);
            g_idle_sweep_power_listener_id = 0;
        }
        if (g_idle_sweep_resume_listener_id != 0)
        {
            cirrus::power::unsubscribe_resume(g_idle_sweep_resume_listener_id);
            g_idle_sweep_resume_listener_id = 0;
        }
        if (g_idle_sweep_memory_monitor)
        {
            if (g_idle_sweep_memory_signal_id != 0)
            {
                g_signal_handler_disconnect(g_idle_sweep_memory_monitor, g_idle_sweep_memory_signal_id);
                g_idle_sweep_memory_signal_id = 0;
            }
            g_clear_object(&g_idle_sweep_memory_monitor);
        }
    }
    else
    {
        reschedule_idle_tab_sweep();
    }
}

//region Externally usable methods

AdwTabPage*
orion_webview_tab_view_get_selected_page(OrionWebviewTabView* view)
{
    return adw_tab_view_get_selected_page(ORION_WEBVIEW_TAB_VIEW(view)->tab_view);
}

AdwTabPage*
orion_webview_tab_view_get_page(OrionWebviewTabView* view, GtkWidget* content)
{
    return orion_webview_tab_view_get_page_with_tab_id(view, orion_webview_tab_content_get_id(ORION_WEBVIEW_TAB_CONTENT(content)));
}

int
orion_webview_tab_view_get_n_pages(OrionWebviewTabView* view)
{
    return adw_tab_view_get_n_pages(ORION_WEBVIEW_TAB_VIEW(view)->tab_view);
}

AdwTabView*
orion_webview_tab_view_get_actual_view(OrionWebviewTabView* view)
{
    return (ORION_WEBVIEW_TAB_VIEW(view)->tab_view);
}

void
orion_webview_tab_view_set_selected_page(OrionWebviewTabView* view, AdwTabPage* page)
{
    AdwTabView* tab_view = ORION_WEBVIEW_TAB_VIEW(view)->tab_view;
    adw_tab_view_set_selected_page(tab_view, page);
}

void
orion_webview_tab_view_set_transfer_next_tab_with_children(OrionWebviewTabView* view, bool val)
{
    view->move_children_to_parent = val;
}

static void
orion_webview_tab_view_set_selected_page_silent(OrionWebviewTabView* view, AdwTabPage* page)
{
    AdwTabView* tab_view = ORION_WEBVIEW_TAB_VIEW(view)->tab_view;

    g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)sync_selected_page_to_backend, NULL);
    adw_tab_view_set_selected_page(tab_view, page);
    g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)sync_selected_page_to_backend, NULL);
}

// convenience method to get page by tab id
static AdwTabPage*
orion_adw_tab_view_get_page_with_tab_id(AdwTabView* tab_view, orion::TabId tab_id)
{
    int n_pages = adw_tab_view_get_n_pages(tab_view);
    for (int i = 0; i < n_pages; i++) {
        AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
        if (container && orion_webview_tab_container_get_id(container) == tab_id) {
            return page;
        }
    }
    return NULL;
}

AdwTabPage*
orion_webview_tab_view_get_page_with_tab_id(OrionWebviewTabView* view, orion::TabId tab_id)
{
    AdwTabView* tab_view = ORION_WEBVIEW_TAB_VIEW(view)->tab_view;
    return orion_adw_tab_view_get_page_with_tab_id(tab_view, tab_id);
}

void
orion_webview_tab_view_select_next_created_tab_with_id(OrionWebviewTabView* view, orion::TabId id)
{
    view->cpp_data.id_to_select = id;
}

void
orion_webview_tab_view_cancel_pending_address_focus(OrionWebviewTabView* view)
{
    if (!view || !ORION_IS_WEBVIEW_TAB_VIEW(view)) return;
    view->cpp_data.id_to_focus_address = orion::TabId(0);
    view->cpp_data.protect_address_focus_tab_id = orion::TabId(0);
    view->cpp_data.pending_create_tab_focus_address_count = 0;
    g_clear_handle_id(&view->focus_address_fallback_timer_id, g_source_remove);
}

gboolean
orion_webview_tab_view_wants_address_focus(OrionWebviewTabView* view)
{
    if (!view || !ORION_IS_WEBVIEW_TAB_VIEW(view)) return FALSE;
    if (view->cpp_data.pending_create_tab_focus_address_count > 0 ||
        view->cpp_data.id_to_focus_address != orion::TabId(0)) {
        return TRUE;
    }
    if (view->cpp_data.protect_address_focus_tab_id != orion::TabId(0)) {
        if (AdwTabPage* page = adw_tab_view_get_selected_page(view->tab_view)) {
            GtkWidget* child = adw_tab_page_get_child(page);
            if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child) &&
                orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(child)) ==
                    view->cpp_data.protect_address_focus_tab_id) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

static void
trigger_address_focus_for_tab(OrionWebviewTabView* view, MainWindow* win, orion::TabId tab_id)
{
    if (!view || !win) return;
    main_window_clear_pending_webview_focus_on_activate(win);
    g_clear_handle_id(&view->focus_address_fallback_timer_id, g_source_remove);
    view->cpp_data.protect_address_focus_tab_id = tab_id;
    view->cpp_data.last_focused_address_tab_id = tab_id;

    if (gtk_window_is_active(GTK_WINDOW(win)) &&
        !main_window_is_command_bar_open(win) &&
        !main_window_get_find_bar_visible(win) &&
        !main_window_is_tab_overview_active_or_closing(win) &&
        !main_window_is_tab_switcher_visible(win)) {
        g_action_group_activate_action(G_ACTION_GROUP(win), "select-address-entry", NULL);
    }

    struct IdleFocusData {
        orion::gtk::WeakRefWrapper view_weak;
        orion::gtk::WeakRefWrapper win_weak;
        orion::TabId tab_id;
    };
    auto* idle_data = new IdleFocusData{
        orion::gtk::WeakRefWrapper(view),
        orion::gtk::WeakRefWrapper(win),
        tab_id,
    };
    g_idle_add_full(
        G_PRIORITY_DEFAULT_IDLE,
        [](gpointer data) -> gboolean {
            auto* d = static_cast<IdleFocusData*>(data);
            auto v_strong = d->view_weak.lock();
            auto w_strong = d->win_weak.lock();
            if (!v_strong || !w_strong) return G_SOURCE_REMOVE;
            OrionWebviewTabView* v = ORION_WEBVIEW_TAB_VIEW(v_strong.get());
            MainWindow* w = MAIN_WINDOW(w_strong.get());
            g_clear_handle_id(&v->focus_address_fallback_timer_id, g_source_remove);
            if (v->cpp_data.protect_address_focus_tab_id != d->tab_id) {
                return G_SOURCE_REMOVE;
            }
            if (gtk_window_is_active(GTK_WINDOW(w)) &&
                !main_window_is_command_bar_open(w) &&
                !main_window_get_find_bar_visible(w) &&
                !main_window_is_tab_overview_active_or_closing(w) &&
                !main_window_is_tab_switcher_visible(w)) {
                g_action_group_activate_action(G_ACTION_GROUP(w), "select-address-entry", NULL);
            }
            return G_SOURCE_REMOVE;
        },
        idle_data,
        [](gpointer data) {
            delete static_cast<IdleFocusData*>(data);
        });
}

void
orion_webview_tab_view_transfer_page(
    OrionWebviewTabView* view, AdwTabPage* page, int pos, AdwTabView* original_view,
    bool transfer_with_children, bool group_with_existing)
{

    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    orion::TabId tab_id = orion_webview_tab_container_get_id(container);
    GtkRoot* target_root = gtk_widget_get_root(GTK_WIDGET(view));
    if (!target_root) {
        orion::log_warning("orion_webview_tab_view_transfer_page: target view has no root widget");
        return;
    }
    MainWindow* target_win = MAIN_WINDOW(target_root);
    orion::WindowId target_window_id = main_window_get_window_id(target_win);

    orion::log_verbose("orion_webview_tab_view_transfer_page: pos=%d tab_id=%lld target_window_id=%lld"
        " transfer_with_children=%d group_with_existing=%d",
        pos, tab_id.value, target_window_id.value, transfer_with_children, group_with_existing
    );

    orion::CanMoveTabQuery query{
        .tab_id = tab_id,
        .target_window_id = target_window_id,
        .target_position = pos,
        .group_with_existing = group_with_existing,
    };

    orion::gtk::WeakRefWrapper view_weak(view);
    orion::gtk::WeakRefWrapper page_weak(page);
    orion::gtk::WeakRefWrapper original_view_weak(original_view);

    global_core_api->can_move_tab(query,
        [view_weak,page_weak,original_view_weak,pos,tab_id,target_window_id,group_with_existing,transfer_with_children]
        (orion::CanMoveTabReply reply){
            VERIFY_LOG(reply.err);

            auto view_strong = view_weak.lock();
            if (!view_strong) return;
            OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

            auto page_strong = page_weak.lock();
            if (!page_strong) return;
            AdwTabPage* page = ADW_TAB_PAGE(page_strong.get());

            auto original_view_strong = original_view_weak.lock();
            if (!original_view_strong) return;
            AdwTabView* original_view = ADW_TAB_VIEW(original_view_strong.get());

            orion::log_verbose("orion_webview_tab_view_transfer_page: tab_id=%lld target_window_id=%lld can_move_tab=%d",
                tab_id.value, target_window_id.value, reply.can_move
            );

            if (!reply.can_move) {
                return;
            }


            view->move_children_to_parent = transfer_with_children;
            view->group_next_tab_with_existing = group_with_existing;
            //if group with existing is true, pos is the position of the parent so we need to calculate
            //whether to transfer to pos or pos+1
            int tmp_pos = pos;
            if(group_with_existing)
            {
                if((original_view != orion_webview_tab_view_get_actual_view(view)) ||
                (adw_tab_view_get_page_position(original_view, page)>pos))
                {
                    tmp_pos++;
                }
            }
            
            orion::log_verbose("orion_webview_tab_view_transfer_page: tab_id=%lld target_window_id=%lld to_pos=%d",
                tab_id.value, target_window_id.value, tmp_pos
            );
            GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
            orion_tab_anim_snapshot_positions(root ? GTK_WIDGET(root) : nullptr);
            adw_tab_view_transfer_page(original_view, page, view->tab_view, tmp_pos);
        });
}

void
orion_webview_tab_view_persist_page_order(OrionWebviewTabView* view, AdwTabPage* page)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));
    if (!page || !view->tab_view) return;

    const int position = adw_tab_view_get_page_position(view->tab_view, page);
    if (position < 0) return;

    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    if (!container) return;

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
    if (!root || !MAIN_IS_WINDOW(root)) return;
    MainWindow* win = MAIN_WINDOW(root);
    orion::WindowId window_id = main_window_get_window_id(win);

    const bool is_pinned = adw_tab_page_get_pinned(page);
    const int n_pinned_pages = adw_tab_view_get_n_pinned_pages(view->tab_view);
    const int n_pages = adw_tab_view_get_n_pages(view->tab_view);
    const int n_unpinned_pages = n_pages - n_pinned_pages;

    orion::TabId tab_after{};
    orion::TabId parent_id{};
    const int position_in_unpinned = position - n_pinned_pages;

    if (!is_pinned && n_unpinned_pages > 1) {
        if (position_in_unpinned == 0) {
            AdwTabPage* next_page = adw_tab_view_get_nth_page(view->tab_view, position + 1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
            parent_id = 0;
        } else if (position_in_unpinned == n_unpinned_pages - 1) {
            parent_id = 0;
        } else {
            AdwTabPage* next_page = adw_tab_view_get_nth_page(view->tab_view, position + 1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
            parent_id = orion_webview_tab_container_get_parent_id(next_container);
        }
    } else if (is_pinned) {
        parent_id = 0;
        if (position + 1 < n_pinned_pages) {
            AdwTabPage* next_page = adw_tab_view_get_nth_page(view->tab_view, position + 1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
        } else if (position + 1 < n_pages) {
            AdwTabPage* next_page = adw_tab_view_get_nth_page(view->tab_view, position + 1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
        } else {
            tab_after = 0;
        }
    }

    orion_webview_tab_container_move_to_window(container, window_id, tab_after, parent_id, false);
}

OrionWebviewTabContent*
orion_webview_tab_view_get_current_tab_content(OrionWebviewTabView* self)
{
    AdwTabPage* page = adw_tab_view_get_selected_page(ORION_WEBVIEW_TAB_VIEW(self)->tab_view);
    if(page == NULL)
    {
        return NULL;
    }
    else
    {
        return orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page)));
    }
}

orion::TlsStatus
orion_webview_tab_view_get_tls_status(OrionWebviewTabView* self)
{
    AdwTabPage* page = adw_tab_view_get_selected_page(ORION_WEBVIEW_TAB_VIEW(self)->tab_view);
    if(page == NULL)
    {
        return orion::TlsStatus::none;
    }
    else
    {
        return orion_webview_tab_container_get_tls_status(ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page)));
    }
}

orion::BackForwardList*
orion_webview_tab_view_get_back_list(OrionWebviewTabView* self)
{
    AdwTabPage* page = adw_tab_view_get_selected_page(ORION_WEBVIEW_TAB_VIEW(self)->tab_view);
    if(page == NULL)
    {
        return NULL;
    }
    else
    {
        return orion_webview_tab_container_get_back_list(ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page)));
    }
}

orion::BackForwardList*
orion_webview_tab_view_get_forward_list(OrionWebviewTabView* self)
{
    AdwTabPage* page = adw_tab_view_get_selected_page(ORION_WEBVIEW_TAB_VIEW(self)->tab_view);
    if(page == NULL)
    {
        return NULL;
    }
    else
    {
        return orion_webview_tab_container_get_forward_list(ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page)));
    }
}

//endregion



//region Navigation methods

gboolean
orion_webview_tab_view_can_go_back(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        return orion_webview_tab_content_can_go_back(current_page);
    }
    else
    {
        return false;
    }
}

gboolean
orion_webview_tab_view_can_go_forward(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        return orion_webview_tab_content_can_go_forward(current_page);
    }
    else
    {
        return false;
    }
}

void
orion_webview_tab_view_go_back(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        orion_webview_tab_content_go_back(current_page);
    }
}

void
orion_webview_tab_view_go_forward(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        orion_webview_tab_content_go_forward(current_page);
    }
}

void
orion_webview_tab_view_go_back_forward_relative_index(OrionWebviewTabView* view, int64_t i)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        orion_webview_tab_content_navigate_to_relative_bf_list_index(current_page, i);
    }
}

void
orion_webview_tab_view_reload(OrionWebviewTabView* view)
{
    AdwTabPage* page = adw_tab_view_get_selected_page(ORION_WEBVIEW_TAB_VIEW(view)->tab_view);
    if (page == NULL)
    {
        return;
    }
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    OrionWebviewTabContent* current_page = container
        ? orion_webview_tab_container_ensure_content_attached(container)
        : NULL;
    if (current_page != NULL)
    {
        orion_webview_tab_content_reload(current_page);
    }
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void
orion_webview_tab_view_show_web_inspector(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        orion_webview_tab_content_show_web_inspector(current_page);
    }
}

void
orion_webview_tab_view_toggle_web_inspector(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        orion_webview_tab_content_toggle_web_inspector(current_page);
    }
}
#endif

void
orion_webview_tab_view_toggle_reader_mode(OrionWebviewTabView* view){
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
    if(!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::Uri uri = orion_webview_tab_view_get_uri(view);

    const auto setting = WEBSITE_SETTING(enable_reader_mode, uri.authority());

    orion::SetSettingQuery query{
            .profile_id = profile_id,
            .key = setting.key(),
            .realm = setting.realm(),
            .key_name = setting.key_name(),
            .type = setting.type(),
            .default_value = setting.default_value_as_string()
    };
    if(view->reader_mode_enabled)
    {
        query.value = orion::settings::marshal_value(orion::settings::ReaderModeWebsiteSetting::off);
    }
    else
    {
        query.value = orion::settings::marshal_value(orion::settings::ReaderModeWebsiteSetting::on);
    }
    global_core_api->set_setting_raw(query, [](orion::SetSettingReply<std::string> reply){
        VERIFY_LOG(reply.err);
        orion::log_verbose("set reader mode setting to value: %s", reply.new_value.c_str());
    });
}

void
orion_webview_tab_view_exit_reader_mode(OrionWebviewTabView* view){
    if(!view->reader_mode_enabled) return;
    
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
    if(!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::Uri uri = orion_webview_tab_view_get_uri(view);

    const auto setting = WEBSITE_SETTING(enable_reader_mode, uri.authority());

    orion::SetSettingQuery query{
            .profile_id = profile_id,
            .key = setting.key(),
            .realm = setting.realm(),
            .key_name = setting.key_name(),
            .type = setting.type(),
            .value = orion::settings::marshal_value(orion::settings::ReaderModeWebsiteSetting::off),
            .default_value = setting.default_value_as_string()
    };
    global_core_api->set_setting_raw(query, [](orion::SetSettingReply<std::string> reply){
        VERIFY_LOG(reply.err);
        orion::log_verbose("set reader mode setting to value: %s", reply.new_value.c_str());
    });
}

//endregion



//region Getters

orion::Uri
orion_webview_tab_view_get_uri(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        return orion_webview_tab_content_get_uri(current_page);
    }
    else
    {
        return orion::Uri::parse_strict("");
    }
}

orion::Uri
orion_webview_tab_view_get_visual_uri(OrionWebviewTabView* view)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        orion::Uri uri = orion_webview_tab_content_get_uri(current_page);

        //masks 
        if (orion_webview_tab_content_can_go_back(current_page) ||
            uri.uri() != "orion://newtab/")
        {
            return uri;
        }
        else
        {
            return orion::Uri::parse_strict("");
        }
    }
    else
    {
        return orion::Uri::parse_strict("");
    }
}

const char*
orion_webview_tab_view_get_title(OrionWebviewTabView* view)
{
    return ORION_WEBVIEW_TAB_VIEW(view)->cpp_data.title.c_str();
}

gboolean
orion_webview_tab_view_get_is_readerable(OrionWebviewTabView* view)
{
    return view->is_readerable;
}

//endregion



//region Fake callbacks used to update ui

static void
sync_reload_button_state(OrionWebviewTabView* view)
{
    if (!view || !view->reload_button || !view->tab_view) return;
    bool is_loading = false;
    if (AdwTabPage* page = adw_tab_view_get_selected_page(view->tab_view)) {
        if (GtkWidget* child = adw_tab_page_get_child(page); child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
            is_loading = orion_webview_tab_container_get_is_loading(ORION_WEBVIEW_TAB_CONTAINER(child));
        }
    }
    const char* desired_icon = is_loading ? "ph-x-symbolic" : "sf-arrow-clockwise-symbolic";
    const char* current_icon = gtk_button_get_icon_name(view->reload_button);
    if (!current_icon || g_strcmp0(current_icon, desired_icon) != 0) {
        gtk_button_set_icon_name(view->reload_button, desired_icon);
    }
    gtk_widget_set_tooltip_text(GTK_WIDGET(view->reload_button), is_loading ? "Stop Loading" : "Reload Page");
}

void
orion_webview_tab_view_navigation_notify(OrionWebviewTabView* view)
{
    //TODO: handle this using the backend instead
    //TODO: possibly warn instead of just return
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));

    //reload button state
    if(view->back_button!=NULL) gtk_widget_set_sensitive(GTK_WIDGET(view->back_button), orion_webview_tab_view_can_go_back(view));
    if(view->forward_button!=NULL) gtk_widget_set_sensitive(GTK_WIDGET(view->forward_button), orion_webview_tab_view_can_go_forward(view));
    sync_reload_button_state(view);

    g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_CAN_GO_BACK]);
    g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_CAN_GO_FORWARD]);
}

//endregion



//region G_CALLBACKs


static bool
is_empty_or_start_page_content(OrionWebviewTabContent* content)
{
    if (!content) return false;
    std::string uri = orion_webview_tab_content_get_uri(content).to_string();
    return uri.empty() ||
           uri == "about:blank" ||
           uri == "orion://newtab" ||
           uri == "orion://newtab/";
}

static bool
should_focus_selected_tab_content(MainWindow* win, OrionWebviewTabView* view, OrionWebviewTabContent* content)
{
    if (!win || !view || !content) return false;
    if (!gtk_window_is_active(GTK_WINDOW(win))) return false;
    if (main_window_is_initial_address_focus_pending(win)) return false;
    if (main_window_is_tab_overview_active_or_closing(win)) return false;
    if (main_window_is_command_bar_open(win)) return false;
    if (main_window_is_tab_switcher_visible(win)) return false;
    if (main_window_get_find_bar_visible(win)) return false;

    const orion::TabId content_id = orion_webview_tab_content_get_id(content);
    if (view->cpp_data.pending_create_tab_focus_address_count > 0) {
        return false;
    }
    if (view->cpp_data.id_to_focus_address != orion::TabId(0) &&
        content_id == view->cpp_data.id_to_focus_address) {
        return false;
    }
    if (view->cpp_data.protect_address_focus_tab_id != orion::TabId(0) &&
        content_id == view->cpp_data.protect_address_focus_tab_id) {
        return false;
    }

    if (GListModel* dialogs = adw_application_window_get_dialogs(ADW_APPLICATION_WINDOW(win))) {
        const guint n_dialogs = g_list_model_get_n_items(dialogs);
        g_object_unref(dialogs);
        if (n_dialogs > 0) return false;
    }

    GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(win));
    if (focus && gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER) != nullptr) {
        return false;
    }

    if (HeaderBar* hb = main_window_get_header_bar(win)) {
        GtkEntry* entry = header_bar_get_address_entry(hb);
        if (entry && ORION_IS_ADDRESS_ENTRY(entry) &&
            (orion_address_entry_has_focus(ORION_ADDRESS_ENTRY(entry)) ||
             orion_address_entry_is_editing(ORION_ADDRESS_ENTRY(entry)))) {
            return false;
        }
    }

    if (focus) {
        if (Sidebar* sb = main_window_get_sidebar(win)) {
            if (focus == GTK_WIDGET(sb) || gtk_widget_is_ancestor(focus, GTK_WIDGET(sb))) {
                for (GtkWidget* w = focus; w != nullptr && w != GTK_WIDGET(sb); w = gtk_widget_get_parent(w)) {
                    if (GTK_IS_EDITABLE(w) || GTK_IS_TEXT(w) || GTK_IS_ENTRY(w) || GTK_IS_SEARCH_ENTRY(w)) {
                        return false;
                    }
                }
            }
        }
    }

    return true;
}

static bool
focus_tab_content_now(MainWindow* win, OrionWebviewTabContent* content)
{
    if (!win || !content) return false;
    if (is_empty_or_start_page_content(content)) {
        GtkWidget* focus = gtk_window_get_focus(GTK_WINDOW(win));
        if (focus && !gtk_widget_get_mapped(focus)) {
            gtk_window_set_focus(GTK_WINDOW(win), nullptr);
        }
        return true;
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(content)) {
        if (gtk_widget_get_mapped(GTK_WIDGET(webview)) &&
            gtk_widget_grab_focus(GTK_WIDGET(webview))) {
            return true;
        }
    }
#endif
    if (gtk_widget_get_mapped(GTK_WIDGET(content)) &&
        gtk_widget_grab_focus(GTK_WIDGET(content))) {
        return true;
    }
    return false;
}

static void
on_page_selected(AdwTabView* self, GParamSpec* pspec, gpointer user_data)
{
    orion::log_verbose("orion_webview_tabview: on_page_selected");
    AdwTabPage* page = adw_tab_view_get_selected_page(self);
    if (!page) {
        orion::log_warning("on_page_selected: no page selected");
        return;
    }

    GtkWidget* child = adw_tab_page_get_child(page);
    //orion_webview_tab_view_uri_changed(ORION_WEBVIEW_TAB_VIEW(user_data), ADW_BIN(page_content), orion_webview_tab_content_get_uri(page_content));
    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(user_data);
    auto& property_bindings = view->cpp_data.page_property_bindings;
    property_bindings.clear();

    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "tab-title", view, "title", G_BINDING_SYNC_CREATE)));
    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "uri", view, "uri", G_BINDING_SYNC_CREATE)));
    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "tls-status", view, "tls-status", G_BINDING_SYNC_CREATE)));
    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "is-readerable", view, "is-readerable", G_BINDING_SYNC_CREATE)));
    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "reader-mode-enabled", view, "reader-mode-enabled", G_BINDING_SYNC_CREATE)));
    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "back-list", view, "back-list", G_BINDING_SYNC_CREATE)));
    property_bindings.emplace_back(g_object_ref(g_object_bind_property(child, "forward-list", view, "forward-list", G_BINDING_SYNC_CREATE)));

    GtkRoot* root_for_overview = gtk_widget_get_root(GTK_WIDGET(view));
    const bool overview_active =
        (root_for_overview && MAIN_IS_WINDOW(root_for_overview) &&
         main_window_is_tab_overview_active_or_closing(MAIN_WINDOW(root_for_overview)));

    orion::gtk::GObjectPtr prev_selected_child_strong = view->cpp_data.prev_selected_page_child_weak.lock();
    const bool page_actually_changed = (prev_selected_child_strong.get() != G_OBJECT(child));
    const orion::TabId selected_tab_id = ORION_IS_WEBVIEW_TAB_CONTAINER(child)
        ? orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(child))
        : orion::TabId(0);
    if (view->cpp_data.protect_address_focus_tab_id != orion::TabId(0) &&
        selected_tab_id != view->cpp_data.protect_address_focus_tab_id) {
        view->cpp_data.protect_address_focus_tab_id = orion::TabId(0);
    }
    if(prev_selected_child_strong)
    {
        if (ORION_IS_WEBVIEW_TAB_CONTAINER(prev_selected_child_strong.get())) {
            OrionWebviewTabContainer* prev_container =
                ORION_WEBVIEW_TAB_CONTAINER(prev_selected_child_strong.get());
            orion_webview_tab_container_set_last_active_time(prev_container, orion::tm::unix_time_utc64_now());
            if (OrionWebviewTabContent* prev_content = orion_webview_tab_container_get_content(prev_container)) {
                orion_webview_tab_content_mark_active(prev_content);
                orion_webview_tab_content_flush_pending_persistence(prev_content);
            }
        }
        g_signal_handlers_disconnect_by_data(prev_selected_child_strong.get(), view);
    }
    orion_webview_tab_view_navigation_notify(ORION_WEBVIEW_TAB_VIEW(user_data));
    g_signal_connect_object(child, "notify::can-go-back", G_CALLBACK(orion_webview_tab_view_navigation_notify), view, G_CONNECT_SWAPPED);
    g_signal_connect_object(child, "notify::can-go-forward", G_CALLBACK(orion_webview_tab_view_navigation_notify), view, G_CONNECT_SWAPPED);
    g_signal_connect_object(child, "notify::is-loading", G_CALLBACK(orion_webview_tab_view_navigation_notify), view, G_CONNECT_SWAPPED);
    view->cpp_data.prev_selected_page_child_weak.reset(child);

    // When switching away from a previous tab, cancel initial-window address focus and clear
    // stale editing/focus from the old tab (unless this switch is activating a brand-new tab
    // that explicitly wants address bar focus).
    const bool wants_address_for_selected =
        view->cpp_data.pending_create_tab_focus_address_count > 0 ||
        (selected_tab_id != orion::TabId(0) &&
         (view->cpp_data.id_to_focus_address == selected_tab_id ||
          view->cpp_data.protect_address_focus_tab_id == selected_tab_id));
    if (page_actually_changed && prev_selected_child_strong &&
        root_for_overview && MAIN_IS_WINDOW(root_for_overview)) {
        MainWindow* root_win = MAIN_WINDOW(root_for_overview);
        main_window_cancel_initial_address_focus(root_win);
        if (HeaderBar* hb = main_window_get_header_bar(root_win)) {
            if (GtkEntry* entry = header_bar_get_address_entry(hb)) {
                if (ORION_IS_ADDRESS_ENTRY(entry)) {
                    if (wants_address_for_selected) {
                        orion_address_entry_reset_editing_for_tab_change(ORION_ADDRESS_ENTRY(entry));
                    } else {
                        orion_address_entry_clear_focus_for_navigation(ORION_ADDRESS_ENTRY(entry));
                    }
                }
            }
        }
    }

    // When selecting a tab from Tab Overview, defer heavy content attachment, wake, and
    // async JS top-bar color/inset probes until finish_tab_overview_close() so the zoom-in
    // spring animation runs completely stutter-free at native display refresh rate.
    if (!overview_active) {
        OrionWebviewTabContent* content = ORION_IS_WEBVIEW_TAB_CONTAINER(child)
            ? orion_webview_tab_container_ensure_content_attached(ORION_WEBVIEW_TAB_CONTAINER(child))
            : orion_webview_tab_view_get_current_tab_content(view);
        if (content) {
            const bool was_suspended = orion_webview_tab_content_get_is_suspended(content) != FALSE;
            if (was_suspended && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                view->cpp_data.pending_unsuspend_tab_id =
                    orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(child));
            }
            orion_webview_tab_content_mark_active(content);
            if (orion_webview_tab_content_needs_wake(content)) {
                orion_webview_tab_content_wake(content);
            }
            bool edit_text_on_page = orion_webview_tab_content_get_edit_text_on_page(content);
            GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
            if (root && MAIN_IS_WINDOW(root)) {
                MainWindow* win = MAIN_WINDOW(root);
                // Reflect the edit_text_on_page state in the action map so that main menu Tools -> Edit Text on Page
                // is updated accordingly
                orion::gtk::set_boolean_action_state(G_ACTION_MAP(win), "edit-text-on-page", edit_text_on_page);
                main_window_sync_trackpad_gestures(win);

                const bool force_focus_content =
                    selected_tab_id != orion::TabId(0) &&
                    ((view->cpp_data.id_to_focus_content == selected_tab_id) ||
                     (view->cpp_data.pending_create_tab_focus_content_count > 0 &&
                      !is_empty_or_start_page_content(content)));

                if (force_focus_content) {
                    if (view->cpp_data.id_to_focus_content == selected_tab_id) {
                        view->cpp_data.id_to_focus_content = orion::TabId(0);
                    }
                    main_window_focus_page_content_for_navigation(win);
                } else if (should_focus_selected_tab_content(win, view, content)) {
                    if (!focus_tab_content_now(win, content)) {
                        struct TabFocusData {
                            orion::gtk::WeakRefWrapper win_weak;
                            orion::gtk::WeakRefWrapper view_weak;
                            orion::gtk::WeakRefWrapper content_weak;
                        };
                        auto* focus_data = new TabFocusData{
                            orion::gtk::WeakRefWrapper(win),
                            orion::gtk::WeakRefWrapper(view),
                            orion::gtk::WeakRefWrapper(content),
                        };
                        g_idle_add_full(
                            G_PRIORITY_DEFAULT_IDLE,
                            [](gpointer data) -> gboolean {
                                auto* d = static_cast<TabFocusData*>(data);
                                auto w_strong = d->win_weak.lock();
                                auto v_strong = d->view_weak.lock();
                                auto c_strong = d->content_weak.lock();
                                if (!w_strong || !v_strong || !c_strong) {
                                    return G_SOURCE_REMOVE;
                                }
                                MainWindow* w = MAIN_WINDOW(w_strong.get());
                                OrionWebviewTabView* v = ORION_WEBVIEW_TAB_VIEW(v_strong.get());
                                OrionWebviewTabContent* c = ORION_WEBVIEW_TAB_CONTENT(c_strong.get());
                                if (main_window_get_current_tab_content(w) == c &&
                                    should_focus_selected_tab_content(w, v, c)) {
                                    focus_tab_content_now(w, c);
                                }
                                return G_SOURCE_REMOVE;
                            },
                            focus_data,
                            [](gpointer data) {
                                delete static_cast<TabFocusData*>(data);
                            });
                    }
                }
            }
        }
    }
    reschedule_idle_tab_sweep();
}

static void
recompute_audio_aggregate(OrionWebviewTabView* view)
{
    bool any_playing = false;
    bool any_playing_unmuted = false;
    int n_pages = adw_tab_view_get_n_pages(view->tab_view);
    for(int i = 0; i < n_pages; i++)
    {
        AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
        if(orion_webview_tab_container_get_is_playing_audio(container))
        {
            any_playing = true;
            if(!orion_webview_tab_container_get_is_muted(container))
            {
                any_playing_unmuted = true;
            }
        }
    }
    view->any_tab_playing_audio = any_playing;
    view->any_tab_playing_audio_unmuted = any_playing_unmuted;
    g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_ANY_TAB_PLAYING_AUDIO]);
    g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_ANY_TAB_PLAYING_AUDIO_UNMUTED]);
}

static void
on_audio_aggregate_container_notify(OrionWebviewTabContainer* container, GParamSpec* pspec, gpointer user_data)
{
    // user_data is the AdwTabView widget, not the OrionWebviewTabView, on purpose -- see comment
    // in on_audio_aggregate_page_attached() below.
    AdwTabView* tab_view = ADW_TAB_VIEW(user_data);
    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(gtk_widget_get_ancestor(GTK_WIDGET(tab_view), ORION_WEBVIEW_TAB_VIEW_TYPE));
    if(view)
    {
        recompute_audio_aggregate(view);
        reschedule_idle_tab_sweep();
    }
}

static void
on_audio_aggregate_page_attached(AdwTabView* self, AdwTabPage* page, gint position, gpointer user_data)
{
    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(user_data);
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    // Tie these listeners to `self` (the AdwTabView widget), not `view`: on_page_selected() calls
    // g_signal_handlers_disconnect_by_data(prev_selected_child, view) whenever the selected tab
    // changes, which would otherwise silently rip these out for every tab as soon as it stops
    // being the selected one.
    g_signal_connect_object(container, "notify::is-playing-audio", G_CALLBACK(on_audio_aggregate_container_notify), self, G_CONNECT_DEFAULT);
    g_signal_connect_object(container, "notify::is-muted", G_CALLBACK(on_audio_aggregate_container_notify), self, G_CONNECT_DEFAULT);
    recompute_audio_aggregate(view);
    reschedule_idle_tab_sweep();
}

static void
on_audio_aggregate_page_detached(AdwTabView* self, AdwTabPage* page, gint position, gpointer user_data)
{
    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(user_data);
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    g_signal_handlers_disconnect_by_data(container, self);
    recompute_audio_aggregate(view);
    reschedule_idle_tab_sweep();
}

static void
on_back_button_clicked(GtkButton* button, gpointer user_data)
{
    orion_webview_tab_view_go_back(ORION_WEBVIEW_TAB_VIEW(user_data));
}

static void
on_forward_button_clicked(GtkButton* button, gpointer user_data)
{
    orion_webview_tab_view_go_forward(ORION_WEBVIEW_TAB_VIEW(user_data));
}

static void
on_reload_button_clicked(GtkButton* /*button*/, gpointer user_data)
{
    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(user_data);
    if (view && view->tab_view) {
        if (AdwTabPage* page = adw_tab_view_get_selected_page(view->tab_view)) {
            if (GtkWidget* child = adw_tab_page_get_child(page); child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(child);
                if (orion_webview_tab_container_get_is_loading(container)) {
                    if (OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container)) {
                        orion_webview_tab_content_stop_loading(content);
                    }
                    return;
                }
            }
        }
    }
    orion_webview_tab_view_reload(view);
}

static void
flush_selected_page_to_backend(OrionWebviewTabView* orion_view)
{
    if (!orion_view || !orion_view->tab_view) return;
    AdwTabView* view = orion_view->tab_view;

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
    if (!MAIN_IS_WINDOW(root)) return;

    MainWindow* win = MAIN_WINDOW(root);
    AdwTabPage* page = adw_tab_view_get_selected_page(view);
    if (!page) return;
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    if (!container) return;

    const orion::WindowId window_id = main_window_get_window_id(win);
    const orion::TabId tab_id = orion_webview_tab_container_get_id(container);

    // Update last active time on the previously selected tab without a get_windows DB round-trip.
    const orion::TabId old_tab_id = orion_view->cpp_data.last_flushed_selected_tab_id;
    if (old_tab_id.value != 0 && old_tab_id != tab_id) {
        if (OrionWebviewTabContainer* old_container =
                main_window_get_orion_webview_tab_container_by_tab_id(win, old_tab_id)) {
            orion_webview_tab_container_set_last_active_time(old_container, orion::tm::unix_time_utc64_now());
        }
    }
    orion_view->cpp_data.last_flushed_selected_tab_id = tab_id;

    // Determine suspended state directly from in-memory tab state (avoiding a get_tabs round-trip).
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    const bool needs_unsuspend =
        (orion_view->cpp_data.pending_unsuspend_tab_id == tab_id) ||
        (content && orion_webview_tab_content_get_is_suspended(content));
    if (orion_view->cpp_data.pending_unsuspend_tab_id == tab_id) {
        orion_view->cpp_data.pending_unsuspend_tab_id = orion::TabId(0);
    }

    orion::UpdateWindowQuery query{};
    query.id = window_id;
    query.selected_tab_id = tab_id;
    query.update_selected_tab_id = true;

    orion::gtk::WeakRefWrapper win_weak(G_OBJECT(win));
    global_core_api->update_window(query, [win_weak, tab_id, needs_unsuspend](orion::Error err){
        VERIFY_LOG(err);
        if (!needs_unsuspend) return;

        orion::UpdateTabQuery tab_query{
            .id = tab_id,
            .is_suspended = false,
            .update_is_suspended = true,
        };
        global_core_api->update_tab(tab_query, [win_weak, tab_id](orion::Error tab_err){
            VERIFY_LOG(tab_err);
            auto win_ptr = win_weak.lock();
            if (!win_ptr) return;
            MainWindow* win = MAIN_WINDOW(win_ptr.get());
            OrionWebviewTabContent* tc = main_window_get_orion_webview_tab_content_by_tab_id(win, tab_id);
            if (tc && orion_webview_tab_content_needs_wake(tc)) {
                orion_webview_tab_content_wake(tc);
                reschedule_idle_tab_sweep();
            }
        });
    });
}

static gboolean
on_sync_selected_page_debounced(gpointer user_data)
{
    OrionWebviewTabView* orion_view = ORION_WEBVIEW_TAB_VIEW(user_data);
    orion_view->sync_selected_page_timer_id = 0;
    flush_selected_page_to_backend(orion_view);
    return G_SOURCE_REMOVE;
}

static void
sync_selected_page_to_backend(AdwTabView* /*view*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    OrionWebviewTabView* orion_view = ORION_WEBVIEW_TAB_VIEW(user_data);
    if (orion_view->sync_selected_page_timer_id != 0)
    {
        g_source_remove(orion_view->sync_selected_page_timer_id);
    }
    orion_view->sync_selected_page_timer_id = g_timeout_add(
        400, on_sync_selected_page_debounced, orion_view);
}

static AdwTabPage*
find_next_live_page(AdwTabView* self, AdwTabPage* excluding_page)
{
    const int n_pages = adw_tab_view_get_n_pages(self);
    const int pos = excluding_page ? adw_tab_view_get_page_position(self, excluding_page) : -1;
    for (int i = pos + 1; i < n_pages; ++i) {
        AdwTabPage* p = adw_tab_view_get_nth_page(self, i);
        if (p && p != excluding_page && !orion_tab_anim_is_closing(p)) {
            return p;
        }
    }
    for (int i = (pos > 0 ? pos - 1 : n_pages - 1); i >= 0; --i) {
        AdwTabPage* p = adw_tab_view_get_nth_page(self, i);
        if (p && p != excluding_page && !orion_tab_anim_is_closing(p)) {
            return p;
        }
    }
    return nullptr;
}

static gboolean
on_tab_view_close_page(AdwTabView* self, AdwTabPage* page, gpointer user_data)
{
    if (!page || orion_tab_anim_is_closing(page)) {
        return GDK_EVENT_STOP;
    }

    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::WindowId window_id = main_window_get_window_id(win);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    int n_pages = adw_tab_view_get_n_pages(self);
    int n_live_pages = 0;
    for (int i = 0; i < n_pages; ++i) {
        AdwTabPage* p = adw_tab_view_get_nth_page(self, i);
        if (p && !orion_tab_anim_is_closing(p)) {
            ++n_live_pages;
        }
    }

    gboolean is_last_page = n_live_pages <= 1;

    if(is_last_page)
    {
        orion_tab_anim_mark_closing(page);
        orion::gtk::WeakRefWrapper self_weak(G_OBJECT(self));
        orion::gtk::WeakRefWrapper page_weak(G_OBJECT(page));

        global_core_api->get_setting(profile_id,
            orion::settings::tabs::close_window_with_last_tab, 
            [self_weak,page_weak](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);
                bool close_window_with_last_tab = reply.value;

                auto page_strong = page_weak.lock();
                if (!page_strong) return;
                AdwTabPage* page = ADW_TAB_PAGE(page_strong.get());
                OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
                OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
                if(!content) return;
                orion_webview_tab_content_close(content,
                    [close_window_with_last_tab,self_weak,page_weak](orion::Error err){
                        // on error, adw_tab_view_close_page_finish below will not be called,
                        // so the tab will remain open
                        VERIFY_LOG(err);

                        auto self_strong = self_weak.lock();
                        if (!self_strong) return;
                        AdwTabView* self = ADW_TAB_VIEW(self_strong.get());

                        auto page_strong = page_weak.lock();
                        if (!page_strong) return;
                        AdwTabPage* page = ADW_TAB_PAGE(page_strong.get());

                        OrionWebviewTabView* orion_tab_view = ORION_WEBVIEW_TAB_VIEW(
                            gtk_widget_get_ancestor(GTK_WIDGET(self), ORION_WEBVIEW_TAB_VIEW_TYPE)
                        );

                        if (!close_window_with_last_tab)
                        {
                            orion_webview_tab_view_new_tab(orion_tab_view);
                            orion_tab_anim_animate_close(page, [self_weak, page_weak]() {
                                auto s = self_weak.lock();
                                auto p = page_weak.lock();
                                if (!s || !p) return;
                                AdwTabView* tv = ADW_TAB_VIEW(s.get());
                                AdwTabPage* pg = ADW_TAB_PAGE(p.get());
                                if (adw_tab_view_get_page_position(tv, pg) >= 0) {
                                    adw_tab_view_close_page_finish(tv, pg, true);
                                    schedule_heap_trim_for_adw_tab_view(tv);
                                }
                            });
                            return;
                        }
                        if (adw_tab_view_get_page_position(self, page) >= 0) {
                            adw_tab_view_close_page_finish(self, page, true);
                            schedule_heap_trim_for_adw_tab_view(self);
                        }
                        if (close_window_with_last_tab)
                        {
                            GtkRoot* win = gtk_widget_get_root(GTK_WIDGET(self));
                            if(win) gtk_window_close(GTK_WINDOW(win));
                        }
                    });
            });
    }
    else
    {
        const bool is_closing_selected = (adw_tab_view_get_selected_page(self) == page);
        orion_tab_anim_mark_closing(page);

        struct CloseBarrier {
            bool anim_done = false;
            bool db_done = false;
            bool db_ok = true;
            bool finished = false;
            orion::gtk::WeakRefWrapper self_weak;
            orion::gtk::WeakRefWrapper page_weak;

            CloseBarrier(AdwTabView* s, AdwTabPage* p) : self_weak(s), page_weak(p) {}

            void try_finish() {
                if (finished || !anim_done || !db_done) return;
                finished = true;
                auto self_strong = self_weak.lock();
                auto page_strong = page_weak.lock();
                if (!self_strong || !page_strong) return;
                AdwTabView* tv = ADW_TAB_VIEW(self_strong.get());
                AdwTabPage* pg = ADW_TAB_PAGE(page_strong.get());
                if (adw_tab_view_get_page_position(tv, pg) >= 0) {
                    adw_tab_view_close_page_finish(tv, pg, db_ok);
                    if (db_ok) {
                        schedule_heap_trim_for_adw_tab_view(tv);
                    }
                }
            }
        };

        auto barrier = std::make_shared<CloseBarrier>(self, page);
        orion::gtk::WeakRefWrapper self_weak(self);
        orion::gtk::WeakRefWrapper page_weak(page);

        // Begin the smooth close collapse immediately on frame 0 so the UI responds with zero latency.
        orion_tab_anim_animate_close(page, [barrier]() {
            barrier->anim_done = true;
            barrier->try_finish();
        });

        if (!is_closing_selected)
        {
            // Closing a background/unrelated tab must never change the active tab.
            OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
            OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
            if (!content) {
                barrier->db_done = true;
                barrier->try_finish();
                return GDK_EVENT_STOP;
            }
            orion_webview_tab_content_close(content,
                [barrier](orion::Error err) {
                    VERIFY_LOG(err);
                    barrier->db_ok = !err;
                    barrier->db_done = true;
                    barrier->try_finish();
                });
            return GDK_EVENT_STOP;
        }

        global_core_api->get_windows({window_id}, [profile_id,self_weak,page_weak,barrier](orion::GetWindowsReply reply){
            VERIFY_LOG(reply.err);

            if (reply.windows.empty()) {
                orion::log_warning("orion_webview_tab_view: on_tab_view_close_page: window not found");
                barrier->db_ok = false;
                barrier->db_done = true;
                barrier->try_finish();
                return;
            }
            orion::WindowDto window = reply.windows.at(0);

            global_core_api->get_setting(profile_id,
                orion::settings::tabs::return_to_last_active_tab_when_closing_current_tab, 
                [self_weak,page_weak,window,barrier](orion::GetSettingReply<bool> reply){
                    VERIFY_LOG(reply.err);

                    bool return_to_last_active_tab = reply.value;

                    auto self_strong = self_weak.lock();
                    auto page_strong = page_weak.lock();
                    if (!self_strong || !page_strong) return;
                    AdwTabView* self = ADW_TAB_VIEW(self_strong.get());
                    AdwTabPage* page = ADW_TAB_PAGE(page_strong.get());

                    // Switch active tab immediately so the webview updates without waiting for the row collapse
                    // and rapid Ctrl+W presses immediately target the next live tab.
                    if (adw_tab_view_get_selected_page(self) == page) {
                        AdwTabPage* target_page = nullptr;
                        if (return_to_last_active_tab) {
                            AdwTabPage* prev_page = orion_adw_tab_view_get_page_with_tab_id(
                                self, window.prev_selected_tab_id
                            );
                            if (prev_page && prev_page != page && !orion_tab_anim_is_closing(prev_page)) {
                                target_page = prev_page;
                            }
                        }
                        if (!target_page) {
                            target_page = find_next_live_page(self, page);
                        }
                        if (target_page) {
                            adw_tab_view_set_selected_page(self, target_page);
                        }
                    }

                    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
                    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
                    if(!content) {
                        barrier->db_done = true;
                        barrier->try_finish();
                        return;
                    }
                    orion_webview_tab_content_close(content,
                        [barrier](orion::Error err){
                            VERIFY_LOG(err);
                            barrier->db_ok = !err;
                            barrier->db_done = true;
                            barrier->try_finish();
                        });
                });
        });
    }


    return GDK_EVENT_STOP;
}

static void
on_tab_page_pinned_changed(AdwTabPage* page, GParamSpec* pspec, gpointer user_data)
{
    orion::log_verbose("orion_webview_tabview: on_tab_page_pinned_changed");
}

static void
on_tab_view_page_attached(AdwTabView* self, AdwTabPage* page, gint position, gpointer user_data)
{
    //TODO: check whether tab page is a child of self
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(user_data);
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::WindowId window_id = main_window_get_window_id(win);

    // double seq_num;
    bool is_pinned = adw_tab_page_get_pinned(page);
    int n_pinned_pages = adw_tab_view_get_n_pinned_pages(self);
    int n_pages = adw_tab_view_get_n_pages(self);
    int n_unpinned_pages = n_pages-n_pinned_pages;

    orion::TabId tab_after{};
    orion::TabId parent_id{};
    int position_in_unpinned = position-n_pinned_pages;
    if((!is_pinned) && n_unpinned_pages>1)
    {
        if(position_in_unpinned==0)
        {
            AdwTabPage* next_page = adw_tab_view_get_nth_page(self, position+1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
            parent_id = 0;
        }
        else if(position_in_unpinned == n_unpinned_pages-1)
        {
            if(view->group_next_tab_with_existing)
            {
                AdwTabPage* prev_page = adw_tab_view_get_nth_page(self, position-1);
                OrionWebviewTabContainer* prev_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(prev_page));
                parent_id = orion_webview_tab_container_get_id(prev_container);
            }
            else
            {
                parent_id = 0;
            }
        }
        else
        {
            AdwTabPage* prev_page = adw_tab_view_get_nth_page(self, position-1);
            OrionWebviewTabContainer* prev_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(prev_page));
            AdwTabPage* next_page = adw_tab_view_get_nth_page(self, position+1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
            if(view->group_next_tab_with_existing)
            {
                parent_id = orion_webview_tab_container_get_id(prev_container); // TODO: check if this is correct
            }
            else
            {
                parent_id = orion_webview_tab_container_get_parent_id(next_container);
            }
        }
    }
    else
    {
        //TODO: validate that a next page actually exists
        parent_id = 0;
        if(position + 1 < n_pages)
        {
            AdwTabPage* next_page = adw_tab_view_get_nth_page(self, position+1);
            OrionWebviewTabContainer* next_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(next_page));
            tab_after = orion_webview_tab_container_get_id(next_container);
        }
        else
        {
            tab_after = 0;
        }
    }
    if(!container) return;
    orion_webview_tab_container_move_to_window(container, window_id, tab_after, parent_id, view->move_children_to_parent);
    view->group_next_tab_with_existing = false;
    view->move_children_to_parent = false;
}

static void
on_tab_view_page_reordered_after_create_window(AdwTabView* self, AdwTabPage* page, gint position, gpointer user_data)
{
    MainWindow* this_win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(this_win);

    // The newly created window should never be private in this case
    orion::CreateWindowQuery query{
        .profile_id = profile_id,
        .icon_name = "window-flat-symbolic",
        .is_tab_group = true,
    };

    auto view_ref = std::make_shared<orion::gtk::WeakRefWrapper>(self);
    auto page_ref = std::make_shared<orion::gtk::WeakRefWrapper>(page);
    global_core_api->create_window(query,[view_ref, page_ref, profile_id](orion::CreateWindowReply reply){
        VERIFY_LOG(reply.err);
        AdwTabView* old_view = ADW_TAB_VIEW(view_ref->get());
        AdwTabPage* page = ADW_TAB_PAGE(page_ref->get());
        if(old_view && page)
        {
            MainWindow* new_win = main_window_new(
                g_application_get_default(), profile_id, reply.id, orion::PrivateMode::no); // never private

            OrionWebviewTabView* orion_webview_tab_view = main_window_get_webview_tab_view(new_win);
            gtk_window_present(GTK_WINDOW(new_win));
            orion_webview_tab_view_transfer_page(orion_webview_tab_view, page, 0, old_view, false, false);
        }


        if(old_view) g_object_unref(old_view);
        if(page) g_object_unref(page);
    });
    g_signal_handlers_unblock_matched(self, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_page_attached, NULL);
    g_signal_handlers_disconnect_matched(self, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_tab_view_page_reordered_after_create_window, NULL);
}

static AdwTabView*
on_tab_view_create_window(AdwTabView* self, gpointer user_data)
{
    g_signal_connect(self, "page-attached", G_CALLBACK(on_tab_view_page_reordered_after_create_window), NULL);

    g_signal_handlers_block_matched(self, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_page_attached, NULL);
    return(self);
}

//endregion



//region Constructor and setup methods

void
orion_webview_tab_view_set_back_button(OrionWebviewTabView* view, GtkButton* button)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));
    if(view->back_button)
    {
        g_signal_handlers_disconnect_by_data(view->back_button, view);
    }
    view->back_button = GTK_BUTTON(button);
    g_signal_connect_object(view->back_button, "clicked", G_CALLBACK(on_back_button_clicked), view, G_CONNECT_DEFAULT);
}

void
orion_webview_tab_view_set_forward_button(OrionWebviewTabView* view, GtkButton* button)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));
    if(view->forward_button)
    {
        g_signal_handlers_disconnect_by_data(view->forward_button, view);
    }
    view->forward_button = GTK_BUTTON(button);
    g_signal_connect_object(view->forward_button, "clicked", G_CALLBACK(on_forward_button_clicked), view, G_CONNECT_DEFAULT);
}

void
orion_webview_tab_view_set_reload_button(OrionWebviewTabView* view, GtkButton* button)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));
    if(view->reload_button)
    {
        g_signal_handlers_disconnect_by_data(view->reload_button, view);
    }
    view->reload_button = GTK_BUTTON(button);
    g_signal_connect_object(view->reload_button, "clicked", G_CALLBACK(on_reload_button_clicked), view, G_CONNECT_DEFAULT);
    sync_reload_button_state(view);
}

static AdwTabPage*
orion_webview_tab_view_insert_page(
    OrionWebviewTabView* view, const orion::TabDto& tab, bool animate_open = false, bool lazy_restore = false)
{
    orion::log_verbose("orion_webview_tab_view_insert_page: seq_num=%f", tab.seq_num);
    int len = adw_tab_view_get_n_pages(view->tab_view);
    //pos ends up being set to the first page after where this one should be inserted
    int pos = 0;
    for(; pos<len; pos++)
    {
        AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, pos);
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));

        bool page_is_pinned = adw_tab_page_get_pinned(page);
        if(orion_webview_tab_container_get_seq_num(container)>tab.seq_num && (page_is_pinned == tab.is_pinned))
        {
            break;
        }
        if(tab.is_pinned && !page_is_pinned)
        {
            break;
        }
    }
    
    OrionWebviewTabContainer* container = orion_webview_tab_container_new(tab.id, tab.seq_num);
    orion_webview_tab_container_set_group_expanded(container, !tab.is_collapsed);
    if (animate_open && gtk_widget_get_mapped(GTK_WIDGET(view))) {
        orion_tab_anim_mark_opening_object(G_OBJECT(container));
    }
    
    OrionWebviewTabContent* content;
    OrionApp* app = ORION_APP(g_application_get_default());
    content = orion_app_get_shared_tab(app, tab.id);
    if(!content)
    {
        orion::gtk::WeakRefWrapper container_weak(container);
        orion::gtk::WeakRefWrapper view_weak(view);
        global_core_api->get_tab_back_forward_list_entries(
            tab.id,
            [tab, container_weak, view_weak, lazy_restore](orion::GetTabBackForwardListReply reply){
            VERIFY_LOG(reply.err);

            auto container_strong = container_weak.lock();
            if(!container_strong) return;
            OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(container_strong.get());

            bool is_selected_page = false;
            if (auto view_strong = view_weak.lock()) {
                OrionWebviewTabView* tv = ORION_WEBVIEW_TAB_VIEW(view_strong.get());
                AdwTabPage* sel = adw_tab_view_get_selected_page(tv->tab_view);
                if (sel && adw_tab_page_get_child(sel) == GTK_WIDGET(container)) {
                    is_selected_page = true;
                }
            }
            const bool effective_lazy = lazy_restore && !is_selected_page;

            OrionApp* app = ORION_APP(g_application_get_default());
            OrionWebviewTabContent* content = orion_app_get_shared_tab(app, tab.id);

            GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(container));
            const bool window_is_active = root && GTK_IS_WINDOW(root) && gtk_window_is_active(GTK_WINDOW(root));
            if(content)
            {
                // Always attach if unparented; only steal an already-parented shared tab when
                // this tab is actually the selected visible tab of an active window.
                if((is_selected_page && window_is_active) || gtk_widget_get_parent(GTK_WIDGET(content)) == NULL)
                {
                    orion_webview_tab_container_set_child_content(container, content);
                }
                if (is_selected_page && orion_webview_tab_content_needs_wake(content))
                {
                    orion_webview_tab_content_wake(content);
                }
                reschedule_idle_tab_sweep();
            }
            else
            {
                content = g_object_ref_sink(
                    orion_webview_tab_content_new_from_dto_lazy(tab, reply.entries, effective_lazy));
                defer([content]{ g_object_unref(content); });
                orion_app_add_shared_pinned_tab(app, content);
                // Newly created tab content has no parent yet; attach it immediately so tab bar/sidebar
                // show its saved title/URL/favicon without spawning WebProcesses for lazy background tabs.
                orion_webview_tab_container_set_child_content(container, content);
                if (is_selected_page && orion_webview_tab_content_needs_wake(content))
                {
                    orion_webview_tab_content_wake(content);
                }
                reschedule_idle_tab_sweep();
            }
        });
    }
    else
    {
        // Only attach immediately if unparented; stealing an already-parented shared tab
        // happens on map() when this container is actually the visible selected tab.
        if(gtk_widget_get_parent(GTK_WIDGET(content)) == NULL)
        {
            orion_webview_tab_container_set_child_content(container, content);
        }
    }

    AdwTabPage* new_page;
    if(!tab.is_pinned)
    {
        new_page = adw_tab_view_insert(ORION_WEBVIEW_TAB_VIEW(view)->tab_view, GTK_WIDGET(container), pos);
    }
    else
    {
        new_page = adw_tab_view_insert_pinned(ORION_WEBVIEW_TAB_VIEW(view)->tab_view, GTK_WIDGET(container), pos);
    }
    // Keep live-thumbnail disabled so Libadwaita uses static cached textures instead of
    // re-snapshotting live WebKitWebViews on every frame of Tab Overview open/close springs.
    adw_tab_page_set_live_thumbnail(new_page, FALSE);
    orion_webview_tab_container_set_tab_page(container, new_page);
    g_object_bind_property(container, "icon", new_page, "icon", G_BINDING_SYNC_CREATE);
    g_object_bind_property(container, "tab-title", new_page, "title", G_BINDING_SYNC_CREATE);
    g_object_bind_property(container, "is-loading", new_page, "loading", G_BINDING_SYNC_CREATE);
    return new_page;
}

static void
orion_webview_tab_view_reorder_page(OrionWebviewTabView* view, AdwTabPage* page, double seq_num)
{
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    orion::TabId tab_id = orion_webview_tab_container_get_id(container);

    orion::log_verbose("orion_webview_tab_view_reorder_page: tab_id=%lld seq_num=%f->%f",
        tab_id.value, orion_webview_tab_container_get_seq_num(container), seq_num
    );

    // Note: executing this code below and calling adw_tab_view_reorder_page can be
    // the cause of erroneous tab ordering when moving parent tab (a tab with at least
    // one child tab in Nested Tabs mode) into a tab that immediately precedes it.
    // It seems that calling adw_tab_view_reorder_page is not needed anymore.

    int old_pos = adw_tab_view_get_page_position(view->tab_view, page);
    int len = adw_tab_view_get_n_pages(view->tab_view);
    //pos ends up being set to the first page after where this one should be inserted
    int pos = 0;
    bool is_pinned = adw_tab_page_get_pinned(page);
    for(; pos<len; pos++)
    {
        AdwTabPage* nth_page = adw_tab_view_get_nth_page(view->tab_view, pos);
        if(nth_page != page)
        {
            bool other_page_is_pinned = adw_tab_page_get_pinned(nth_page);
            if(!!other_page_is_pinned == !!is_pinned)
            {
                OrionWebviewTabContainer* nth_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(nth_page));
                if(orion_webview_tab_container_get_seq_num(nth_container)>seq_num)
                {
                    break;
                }
            }
            if(is_pinned && !other_page_is_pinned)
            {
                break;
            }
        }
    }
    //if pos is higher than this page's original position, we should insert into pos-1 as new position
    const int target_pos = pos < old_pos ? pos : pos - 1;
    if (target_pos != old_pos && target_pos >= 0 && target_pos < len) {
        GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
        orion_tab_anim_snapshot_positions(root ? GTK_WIDGET(root) : nullptr);
        adw_tab_view_reorder_page(view->tab_view, page, target_pos);
    }
    orion_webview_tab_container_set_content_seq_num(container, seq_num, UpdateBackend::no);
    orion::log_verbose("orion_webview_tab_view_reorder_page: attempted reordering page with id %ld to pos %i", orion_webview_tab_container_get_id(container).value, target_pos);
}

void
orion_webview_tab_view_new_tab_with_uri(
    OrionWebviewTabView* view, const char* uri, const OrionWebviewTabViewNewTabOptions& options)
{
    if (!uri) {
        orion::log_warning("orion_webview_tab_view_new_tab_with_uri: uri is null");
        return;
    }

    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
    orion::WindowId window_id = main_window_get_window_id(win);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::TabId current_tab_id = main_window_get_current_tab_id(win);
    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper view_weak(view);

    std::string uri_str = uri; // need to wrap this in std::string for the lambda capture

    GAction* open_new_tab_next_to_current_setting = g_action_map_lookup_action(G_ACTION_MAP(win), "open-new-tab-next-to-current-tab");
    GVariant_autoptr open_new_tab_next_to_current_state = g_action_get_state(open_new_tab_next_to_current_setting);
    GAction* show_nested_vertical_tabs_setting = g_action_map_lookup_action(G_ACTION_MAP(win), "show-nested-tabs");
    GVariant_autoptr show_nested_vertical_tabs_state = g_action_get_state(show_nested_vertical_tabs_setting);
    bool open_new_tab_next_to_current_tab = g_variant_get_boolean(open_new_tab_next_to_current_state);
    bool show_nested_vertical_tabs = g_variant_get_boolean(show_nested_vertical_tabs_state);

    orion::CreateTabQuery query{
        .window_id = window_id,
        .name = "",
        .icon_name = "",
        .is_pinned = false,
        .is_suspended = false,
        .uri = uri_str,
    };

    AdwTabPage* selected_page = adw_tab_view_get_selected_page(view->tab_view);
    OrionWebviewTabContainer* selected_container = NULL;
    if(selected_page)
    {
        selected_container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(selected_page));
    }

    bool force_open_next_to_current = options.force_open_next_to_current;

    if (open_new_tab_next_to_current_tab || force_open_next_to_current) {
        if(show_nested_vertical_tabs)
        {
            // No selection yet (a space that is still loading): the tab goes at the top level
            if(selected_container)
            {
                query.parent_tab_id = orion_webview_tab_container_get_parent_id(selected_container);
                orion::TabId selected_tab_id = orion_webview_tab_container_get_id(selected_container);
                //needs to possibly be moved after the selected container's children
                int n_pages = adw_tab_view_get_n_pages(view->tab_view);
                int selected_pos = adw_tab_view_get_page_position(view->tab_view, selected_page);

                int i = selected_pos + 1; //will hold 1+last child position (or 1 + selected_pos if no children exist) after this for loop

                for(std::vector<orion::TabId> parent_ids_stack{selected_tab_id}; i<n_pages; i++)
                {
                    AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
                    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));

                    orion::TabId parent_id = orion_webview_tab_container_get_parent_id(container);
                    auto it = std::find(parent_ids_stack.begin(), parent_ids_stack.end(), parent_id);
                    if(it != parent_ids_stack.end())
                    {
                        parent_ids_stack.erase(it+1, parent_ids_stack.end());

                        parent_ids_stack.push_back(orion_webview_tab_container_get_id(container));
                    }
                    else
                    {
                        break;
                    }
                }

                //i is guaranteed to be >0, <= n_pages, thus page before always exists
                AdwTabPage* page_before = adw_tab_view_get_nth_page(view->tab_view, i-1);
                OrionWebviewTabContainer* container_before = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page_before));
                double seq_num_before = orion_webview_tab_container_get_seq_num(container_before);
                if(i<n_pages)
                {
                    AdwTabPage* page_after = adw_tab_view_get_nth_page(view->tab_view, i);
                    OrionWebviewTabContainer* container_after = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page_after));
                    double seq_num_after = orion_webview_tab_container_get_seq_num(container_after);
                    query.seq_num = (seq_num_before + seq_num_after)/2;
                }
                else
                {
                    query.seq_num = seq_num_before+1;
                }
            }
        }
        else
        {
            int n_pages = adw_tab_view_get_n_pages(view->tab_view);
            if(n_pages == 0)
            {
                query.seq_num = 0;
            }
            else
            {
                if(!selected_page)
                {
                    orion::log_warning("orion_webview_tab_view_new_tab_with_uri(): tab view has no tab selected despite having tabs, something is wrong");
                    AdwTabPage* last_page = adw_tab_view_get_nth_page(view->tab_view, n_pages-1);
                    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(last_page));
                    query.seq_num = orion_webview_tab_container_get_seq_num(container)+1;
                }
                int selected_pos = adw_tab_view_get_page_position(view->tab_view, selected_page);
                if(selected_pos == n_pages-1)
                {
                    AdwTabPage* last_page = adw_tab_view_get_nth_page(view->tab_view, n_pages-1);
                    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(last_page));
                    query.seq_num = orion_webview_tab_container_get_seq_num(container)+1;
                }
                else
                {
                    AdwTabPage* page_after = adw_tab_view_get_nth_page(view->tab_view, selected_pos+1);
                    OrionWebviewTabContainer* container_after = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page_after));
                    double seq_num_before = orion_webview_tab_container_get_seq_num(selected_container);
                    double seq_num_after = orion_webview_tab_container_get_seq_num(container_after);
                    query.seq_num = (seq_num_before + seq_num_after) / 2;
                }
            }
        }
    }

    bool focus_address_entry = options.focus_address_entry;
    bool autoselect = options.autoselect;
    bool ignore_when_opening_setting = options.ignore_when_opening_setting;

    if(!ignore_when_opening_setting && win)
    {
        autoselect = orion::gtk::get_boolean_action_state(G_ACTION_MAP(win), "when-opening-link-in-new-tab-make-it-active");
    }
    focus_address_entry = autoselect ? focus_address_entry : false;
    const bool focus_content_on_select = autoselect && !focus_address_entry;

    if (focus_address_entry) {
        view->cpp_data.pending_create_tab_focus_address_count++;
        view->cpp_data.id_to_focus_content = orion::TabId(0);
        if (win) {
            main_window_clear_pending_webview_focus_on_activate(win);
        }
    } else if (focus_content_on_select) {
        view->cpp_data.pending_create_tab_focus_content_count++;
        orion_webview_tab_view_cancel_pending_address_focus(view);
        if (win) {
            main_window_focus_page_content_for_navigation(win);
        }
    }

    global_core_api->create_tab(query, [win_weak,focus_address_entry,focus_content_on_select,view_weak,autoselect](orion::CreateTabReply reply){
        auto view_strong = view_weak.lock();
        if (view_strong) {
            OrionWebviewTabView* tv = ORION_WEBVIEW_TAB_VIEW(view_strong.get());
            if (focus_address_entry && tv->cpp_data.pending_create_tab_focus_address_count > 0) {
                tv->cpp_data.pending_create_tab_focus_address_count--;
            }
            if (focus_content_on_select && tv->cpp_data.pending_create_tab_focus_content_count > 0) {
                tv->cpp_data.pending_create_tab_focus_content_count--;
            }
        }

        VERIFY_LOG(reply.err);
        if (reply.err) return;
        if (!view_strong) return;

        OrionWebviewTabView* tv = ORION_WEBVIEW_TAB_VIEW(view_strong.get());
        AdwTabPage* existing_page = orion_webview_tab_view_get_page_with_tab_id(tv, reply.id);
        auto win_strong = win_weak.lock();
        MainWindow* w = win_strong ? MAIN_WINDOW(win_strong.get()) : nullptr;

        if (focus_address_entry) {
            tv->cpp_data.protect_address_focus_tab_id = reply.id;
            if (existing_page) {
                if (autoselect && adw_tab_view_get_selected_page(tv->tab_view) != existing_page) {
                    adw_tab_view_set_selected_page(tv->tab_view, existing_page);
                }
                if (w) {
                    trigger_address_focus_for_tab(tv, w, reply.id);
                }
            } else {
                tv->cpp_data.id_to_focus_address = reply.id;
                if (autoselect) {
                    orion_webview_tab_view_select_next_created_tab_with_id(tv, reply.id);
                }
                g_clear_handle_id(&tv->focus_address_fallback_timer_id, g_source_remove);

                struct FallbackFocusData {
                    orion::gtk::WeakRefWrapper view_weak;
                    orion::gtk::WeakRefWrapper win_weak;
                    orion::TabId tab_id;
                };
                auto* fb_data = new FallbackFocusData{
                    orion::gtk::WeakRefWrapper(tv),
                    win_weak,
                    reply.id,
                };
                // Fallback focus trigger in case the tab was already attached before the callback ran.
                tv->focus_address_fallback_timer_id = g_timeout_add_full(
                    G_PRIORITY_DEFAULT,
                    60,
                    [](gpointer user_data) -> gboolean {
                        auto* d = static_cast<FallbackFocusData*>(user_data);
                        auto v_strong = d->view_weak.lock();
                        auto w_strong_inner = d->win_weak.lock();
                        if (v_strong) {
                            OrionWebviewTabView* v = ORION_WEBVIEW_TAB_VIEW(v_strong.get());
                            v->focus_address_fallback_timer_id = 0;
                            if (v->cpp_data.id_to_focus_address != d->tab_id &&
                                v->cpp_data.protect_address_focus_tab_id != d->tab_id) {
                                return G_SOURCE_REMOVE;
                            }
                            v->cpp_data.id_to_focus_address = orion::TabId(0);
                            if (w_strong_inner) {
                                trigger_address_focus_for_tab(v, MAIN_WINDOW(w_strong_inner.get()), d->tab_id);
                            }
                        }
                        return G_SOURCE_REMOVE;
                    },
                    fb_data,
                    [](gpointer user_data) {
                        delete static_cast<FallbackFocusData*>(user_data);
                    });
            }
            return;
        }

        if (focus_content_on_select) {
            tv->cpp_data.id_to_focus_content = reply.id;
            if (existing_page) {
                if (adw_tab_view_get_selected_page(tv->tab_view) != existing_page) {
                    adw_tab_view_set_selected_page(tv->tab_view, existing_page);
                }
                if (w) {
                    main_window_focus_page_content_for_navigation(w);
                }
            } else {
                orion_webview_tab_view_select_next_created_tab_with_id(tv, reply.id);
            }
            return;
        }

        if (autoselect) {
            if (existing_page) {
                if (adw_tab_view_get_selected_page(tv->tab_view) != existing_page) {
                    adw_tab_view_set_selected_page(tv->tab_view, existing_page);
                }
            } else {
                orion_webview_tab_view_select_next_created_tab_with_id(tv, reply.id);
            }
        }
    });
}

void
orion_webview_tab_view_new_tab(OrionWebviewTabView* view)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
    if (!root || !ORION_IS_WINDOW(root)) {
        orion_webview_tab_view_new_tab_with_uri(view, "orion://newtab/", {
            .focus_address_entry = true,
            .autoselect = true,
            .ignore_when_opening_setting = true,
        });
        return;
    }

    orion::ProfileId profile_id = orion_window_get_profile_id(ORION_WINDOW(root));
    orion::gtk::WeakRefWrapper view_weak(view);

    global_core_api->get_setting(
        profile_id,
        orion::settings::general::new_tabs_open_with,
        [view_weak, profile_id](orion::GetSettingReply<orion::settings::NewTabsOpenWith> reply) {
            VERIFY_LOG(reply.err);
            auto view_strong = view_weak.lock();
            if (!view_strong) return;
            OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

            auto open_uri = [](OrionWebviewTabView* tv, const std::string& uri, bool focus_addr) {
                orion_webview_tab_view_new_tab_with_uri(tv, uri.c_str(), {
                    .focus_address_entry = focus_addr,
                    .autoselect = true,
                    .ignore_when_opening_setting = true,
                });
            };

            switch (reply.value) {
                case orion::settings::NewTabsOpenWith::empty_page:
                    open_uri(self, "about:blank", true);
                    break;
                case orion::settings::NewTabsOpenWith::same_page: {
                    std::string uri = "orion://newtab/";
                    if (OrionWebviewTabContent* current = orion_webview_tab_view_get_current_tab_content(self)) {
                        std::string current_uri = orion_webview_tab_content_get_uri(current).uri();
                        if (!current_uri.empty()) uri = std::move(current_uri);
                    }
                    open_uri(self, uri, true);
                    break;
                }
                case orion::settings::NewTabsOpenWith::homepage:
                    global_core_api->get_setting(
                        profile_id,
                        orion::settings::general::homepage,
                        [view_weak](orion::GetSettingReply<std::string> hp_reply) {
                            VERIFY_LOG(hp_reply.err);
                            auto inner_strong = view_weak.lock();
                            if (!inner_strong) return;
                            OrionWebviewTabView* tv = ORION_WEBVIEW_TAB_VIEW(inner_strong.get());

                            std::string trimmed = hp_reply.value;
                            auto first = trimmed.find_first_not_of(" \t\r\n");
                            if (first == std::string::npos) {
                                trimmed.clear();
                            } else {
                                auto last = trimmed.find_last_not_of(" \t\r\n");
                                trimmed = trimmed.substr(first, last - first + 1);
                            }

                            std::string target = "orion://newtab/";
                            if (!trimmed.empty()) {
                                orion::Uri parsed = orion::Uri::parse_user_input(trimmed.c_str());
                                if (!parsed.uri().empty()) {
                                    target = parsed.uri();
                                }
                            }
                            orion_webview_tab_view_new_tab_with_uri(tv, target.c_str(), {
                                .focus_address_entry = true,
                                .autoselect = true,
                                .ignore_when_opening_setting = true,
                            });
                        }
                    );
                    break;
                case orion::settings::NewTabsOpenWith::start_page:
                case orion::settings::NewTabsOpenWith::notes:
                case orion::settings::NewTabsOpenWith::not_set:
                default:
                    open_uri(self, "orion://newtab/", true);
                    break;
            }
        }
    );
}

void
orion_webview_tab_view_load_uri(OrionWebviewTabView* view, orion::Uri uri)
{
    OrionWebviewTabContent* current_page = orion_webview_tab_view_get_current_tab_content(view);
    if(current_page!=NULL)
    {
        const std::string uri_str = uri.uri();
        const bool is_nav_link = !uri_str.empty() &&
                                 uri_str != "about:blank" &&
                                 uri_str != "orion://newtab" &&
                                 uri_str != "orion://newtab/";
        orion_webview_tab_content_load_uri(current_page, uri);
        if (is_nav_link) {
            if (MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(view))) {
                main_window_focus_page_content_for_navigation(win);
            }
        }
    }
}

static void
orion_webview_tab_view_load_tab_from_dto(
    OrionWebviewTabView* view,
    const orion::TabDto& dto,
    bool set_selected,
    bool animate_open = false,
    bool lazy_restore = false)
{
    orion::log_verbose("orion_webview_tab_view_load_tab_from_dto: id=%d seq_num=%f is_pinned=%d",
        dto.id, dto.seq_num, dto.is_pinned
    );
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_VIEW(view));


    g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_page_attached, NULL);
    AdwTabPage* new_page = orion_webview_tab_view_insert_page(view, dto, animate_open, lazy_restore);
    g_signal_connect(new_page, "notify::pinned", G_CALLBACK(on_tab_page_pinned_changed), view);
    g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_page_attached, NULL);
    if(set_selected) adw_tab_view_set_selected_page(view->tab_view, new_page);
    if (dto.is_pinned) 
    {
        orion::log_verbose("orion_webview_tab_view_load_tab_from_dto: tab_id=%lld is_pinned=%d", dto.id, dto.is_pinned);
    }
}

void
orion_webview_tab_view_load_bookmark(OrionWebviewTabView* view, orion::BookmarkId id)
{
    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(view);
    orion::GetBookmarksQuery query{
        .ids = {id},
    };
    global_core_api->get_bookmarks(query, [wrapped_ref](orion::GetBookmarksReply reply){
        VERIFY_LOG(reply.err);
        OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(wrapped_ref->get());
        if(view)
        {
            for(orion::BookmarkDto& bookmark : reply.bookmarks)
            {
                orion_webview_tab_view_new_tab_with_uri(view, bookmark.address.c_str());
            }
            g_object_unref(view);
        }
    });
}

void
orion_webview_tab_view_load_bookmark_folder(OrionWebviewTabView* view, orion::BookmarkFolderId id)
{
    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(view);
    orion::ProfileId profile_id = main_window_get_current_profile_id(MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view))));
    global_core_api->get_bookmark_folder_ids(profile_id, [wrapped_ref, id, profile_id](orion::GetBookmarkFolderIdsReply reply){
        VERIFY_LOG(reply.err);
        global_core_api->get_bookmark_folders(reply.ids, [wrapped_ref, id, profile_id](orion::GetBookmarkFoldersReply reply)
        {
            VERIFY_LOG(reply.err);
            auto folders = std::make_shared<std::vector<orion::BookmarkFolderDto>>(reply.folders);
            orion::GetBookmarkIdsQuery query{};
            query.profile_id = profile_id;
            global_core_api->get_bookmark_ids(query, [wrapped_ref, id, folders](orion::GetBookmarkIdsReply reply)
            {
                VERIFY_LOG(reply.err);
                orion::GetBookmarksQuery query{
                    .ids = reply.ids,
                };
                global_core_api->get_bookmarks(query, [wrapped_ref, id, folders](orion::GetBookmarksReply reply)
                {
                    VERIFY_LOG(reply.err);
                    auto& bookmarks = reply.bookmarks;
                    OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(wrapped_ref->get());
                    if(view)
                    {
                        std::vector<orion::BookmarkFolderId> bookmark_folders_to_open = {id};
                        bool flag = true;
                        while(flag)
                        {
                            flag = false;
                            for(auto it = folders->begin(); it!=folders->end(); ++it)
                            {
                                std::optional<orion::BookmarkFolderId> parent_folder_id = it->parent_folder_id;
                                auto search_it = std::find_if(bookmark_folders_to_open.begin(), bookmark_folders_to_open.end(),
                                    [parent_folder_id](orion::BookmarkFolderId a){return a==parent_folder_id;});
                                if(search_it!=bookmark_folders_to_open.end())
                                {
                                    flag = true;
                                    bookmark_folders_to_open.push_back(it->id);
                                    it = --folders->erase(it);
                                }
                            }
                        }

                        std::vector<orion::BookmarkDto*> bookmarks_to_open;

                        for(orion::BookmarkDto& bookmark : bookmarks)
                        {
                            auto parent_folder_id = bookmark.parent_folder_id;
                            auto search_it = std::find_if(bookmark_folders_to_open.begin(), bookmark_folders_to_open.end(),
                                [parent_folder_id](orion::BookmarkFolderId a){return a==parent_folder_id;});
                            if(search_it!=bookmark_folders_to_open.end())
                            {
                                bookmarks_to_open.push_back(&bookmark);
                            }
                        }
                        


                        for(auto bookmark : bookmarks_to_open)
                        {
                            orion_webview_tab_view_new_tab_with_uri(view, bookmark->address.c_str());
                        }
                        g_object_unref(view);
                    }
                });
            });
        });
    });
}

static void
on_tab_view_setup_menu(AdwTabView* self, AdwTabPage* page, gpointer user_data)
{
    GMenu* menu = G_MENU(adw_tab_view_get_menu_model(self));
    g_menu_remove_all(menu);

    orion::log_verbose("orion_webview_tabview: on_tab_view_setup_menu: self=%p page=%p menu=%p",
        self, page, menu
    );

    if (page == NULL) {
        // this means that the context menu is being closed
        return;
    }

    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
    orion::TabId tab_id = orion_webview_tab_container_get_id(container);

    orion::GetOtherTabIdsQuery other_tab_ids_query{
        .exclude_tab_id = tab_id,
    };

    orion::gtk::WeakRefWrapper self_weak(self);
    orion::gtk::WeakRefWrapper page_weak(page);

    global_core_api->get_other_tab_ids(other_tab_ids_query, [self_weak,page_weak](orion::GetOtherTabIdsReply reply){
        VERIFY_LOG(reply.err);

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        AdwTabView* self = ADW_TAB_VIEW(self_strong.get());

        auto page_strong = page_weak.lock();
        if (!page_strong) return;
        AdwTabPage* page = ADW_TAB_PAGE(page_strong.get());

        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
        GMenu* menu = G_MENU(adw_tab_view_get_menu_model(self));

        orion::gtk::fill_tab_context_menu(menu, win, self, page, reply, orion::gtk::CreateTabContextMenuType::main_tabbar);
    });
}

static void
orion_webview_tab_view_force_close_page_silent(OrionWebviewTabView* view, AdwTabPage* page)
{
    if(gtk_widget_get_native(GTK_WIDGET(view->tab_view)))
    {
        g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_close_page, NULL);
        adw_tab_view_set_page_pinned(view->tab_view, page, false);
        adw_tab_view_close_page(view->tab_view, page);
        g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_close_page, NULL);
        orion_webview_tab_view_schedule_heap_trim(view);
    }
}

void
orion_webview_tab_view_dispose_of_pinned(OrionWebviewTabView* view)
{
    int n_pinned = adw_tab_view_get_n_pinned_pages(view->tab_view);
    for(int i = 0; i<n_pinned; i++)
    {
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(adw_tab_view_get_nth_page(view->tab_view, i)));
        orion_webview_tab_container_set_child_content(container, NULL);
    }
}

static void
orion_webview_tab_view_handle_tab_change(OrionWebviewTabView* view, const orion::TabsChange& change, std::vector<orion::WindowId> window_ids)
{
    // orion::log_verbose("orion_webview_tab_view_handle_tab_change: window_id=%d created=%zu deleted=%zu updated=%zu",
    //     window_id.value, change.created.size(), change.deleted.size(), change.updated.size()
    // );
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
    orion::gtk::WeakRefWrapper view_weak(view);

    auto change_handler = [change=std::move(change),window_ids,view_weak](){

        auto view_strong = view_weak.lock();
        if (!view_strong) return;
        OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

        for(const orion::TabDto& tab_created : change.created)
        {
            if(std::find(window_ids.begin(), window_ids.end(), tab_created.window_id) != window_ids.end())
            {
                const bool is_blank_or_newtab =
                    tab_created.uri.empty() ||
                    tab_created.uri == "about:blank" ||
                    tab_created.uri == "orion://newtab" ||
                    tab_created.uri == "orion://newtab/";
                const bool to_focus_address =
                    (tab_created.id == view->cpp_data.id_to_focus_address) ||
                    (view->cpp_data.pending_create_tab_focus_address_count > 0) ||
                    ((tab_created.id == view->cpp_data.id_to_select) && is_blank_or_newtab);
                const bool to_focus_content =
                    !to_focus_address &&
                    ((tab_created.id == view->cpp_data.id_to_focus_content) ||
                     (view->cpp_data.pending_create_tab_focus_content_count > 0));
                const bool to_be_force_selected =
                    (tab_created.id == view->cpp_data.id_to_select) ||
                    to_focus_address ||
                    to_focus_content;

                if (to_focus_address) {
                    view->cpp_data.protect_address_focus_tab_id = tab_created.id;
                } else if (to_focus_content) {
                    view->cpp_data.id_to_focus_content = tab_created.id;
                }

                orion_webview_tab_view_load_tab_from_dto(view, tab_created, to_be_force_selected, /*animate_open=*/true);

                if (tab_created.id == view->cpp_data.id_to_select) {
                    view->cpp_data.id_to_select = orion::TabId(0);
                }
                if (to_focus_address) {
                    view->cpp_data.id_to_focus_address = orion::TabId(0);
                    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
                    if (root && MAIN_IS_WINDOW(root)) {
                        trigger_address_focus_for_tab(view, MAIN_WINDOW(root), tab_created.id);
                    }
                } else if (to_focus_content) {
                    if (view->cpp_data.id_to_focus_content == tab_created.id) {
                        view->cpp_data.id_to_focus_content = orion::TabId(0);
                    }
                    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(view));
                    if (root && MAIN_IS_WINDOW(root)) {
                        main_window_focus_page_content_for_navigation(MAIN_WINDOW(root));
                    }
                }
            }
        }
        for(orion::TabId tab_deleted : change.deleted)
        {
            int n_pages = adw_tab_view_get_n_pages(view->tab_view);
            for(int i = 0; i<n_pages; i++)
            {
                AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
                OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
                if (container)
                {
                    orion::TabId tab_id = orion_webview_tab_container_get_id(container);
                    if(tab_id == tab_deleted)
                    {
                        if (orion_tab_anim_is_closing(page)) {
                            // Already animating out via on_tab_view_close_page(); let its barrier finish cleanly.
                            break;
                        }
                        if (adw_tab_view_get_selected_page(view->tab_view) == page) {
                            if (AdwTabPage* next_live = find_next_live_page(view->tab_view, page)) {
                                adw_tab_view_set_selected_page(view->tab_view, next_live);
                            }
                        }
                        orion::gtk::WeakRefWrapper view_weak_inner(view);
                        orion::gtk::WeakRefWrapper page_weak_inner(page);
                        orion_tab_anim_animate_close(page, [view_weak_inner, page_weak_inner]() {
                            auto v = view_weak_inner.lock();
                            auto p = page_weak_inner.lock();
                            if (!v || !p) return;
                            OrionWebviewTabView* tv = ORION_WEBVIEW_TAB_VIEW(v.get());
                            AdwTabPage* pg = ADW_TAB_PAGE(p.get());
                            if (adw_tab_view_get_page_position(tv->tab_view, pg) >= 0) {
                                orion_webview_tab_view_force_close_page_silent(tv, pg);
                            }
                        });
                        break;
                    }
                }
            }
        }
        for(const orion::TabDto& tab_updated : change.updated)
        {
            //finds associated tab, reorders, sets seq_num

            if(std::find(window_ids.begin(), window_ids.end(), tab_updated.window_id) != window_ids.end())
            {
                int n_pages = adw_tab_view_get_n_pages(view->tab_view);
                bool tab_exists = false;
                for(int i = 0; i<n_pages; i++)
                {
                    AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
                    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
                    if(orion_webview_tab_container_get_id(container) == tab_updated.id)
                    {
                        g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_page_attached, NULL);

                        // first change is_pinned and only then reorder (change position) to avoid issues with
                        // adwaita tab page indexing
                        if (tab_updated.is_pinned != adw_tab_page_get_pinned(page)) {
                            orion::log_verbose("orion_webview_tab_view_handle_tab_change: tab_id=%lld is_pinned=%d->%d",
                                tab_updated.id, adw_tab_page_get_pinned(page), tab_updated.is_pinned
                            );
                            adw_tab_view_set_page_pinned(view->tab_view, page, tab_updated.is_pinned);
                            orion_webview_tab_view_reorder_page(view, page, tab_updated.seq_num);
                        }

                        //if (tab_updated.seq_num != orion_webview_tab_content_get_seq_num(content)) {
                            orion::log_verbose("orion_webview_tab_view_handle_tab_change: tab_id=%lld seq_num=%f->%f",
                                tab_updated.id, orion_webview_tab_container_get_seq_num(container), tab_updated.seq_num
                            );
                            orion_webview_tab_view_reorder_page(view, page, tab_updated.seq_num);
                        //}

                        if (tab_updated.is_suspended != orion_webview_tab_container_get_is_suspended(container)) {
                            orion::log_verbose("orion_webview_tab_view_handle_tab_change: tab_id=%lld is_suspended=%d->%d",
                                tab_updated.id, orion_webview_tab_container_get_is_suspended(container), tab_updated.is_suspended
                            );
                            OrionWebviewTabContent* tab_content = orion_webview_tab_container_get_content(container);
                            if (tab_updated.is_suspended) {
                                if (tab_content) {
                                    orion_webview_tab_content_suspend_webview(tab_content);
                                } else {
                                    orion_webview_tab_container_set_content_is_suspended(container, true);
                                }
                            } else if (!tab_content || !orion_webview_tab_content_is_lazy_unloaded(tab_content)) {
                                orion_webview_tab_container_set_content_is_suspended(container, false);
                            }
                        }
                        
                        if (tab_updated.parent_tab_id != orion_webview_tab_container_get_parent_id(container)) {
                            orion::log_verbose("orion_webview_tab_view_handle_tab_change: tab_id=%lld parent_id=%lld->%lld",
                                tab_updated.id, orion_webview_tab_container_get_parent_id(container), tab_updated.parent_tab_id
                            );
                            orion_webview_tab_container_set_parent_id(container, tab_updated.parent_tab_id);
                        }
                        g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (void*)on_tab_view_page_attached, NULL);
                        tab_exists = true;
                        break;
                    }
                }
                if(!tab_exists)
                {
                    orion_webview_tab_view_load_tab_from_dto(view, tab_updated, false);
                }
            }
            else
            {
                int n_pages = adw_tab_view_get_n_pages(view->tab_view);
                for(int i = 0; i<n_pages; i++)
                {
                    AdwTabPage* page = adw_tab_view_get_nth_page(view->tab_view, i);
                    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(page));
                    if(orion_webview_tab_container_get_id(container) == tab_updated.id)
                    {
                        orion_webview_tab_view_force_close_page_silent(view, page);
                        break;
                    }
                }
            }
        }
    };

        
    // if(!win)
    // {
    //     orion::log_debug("orion_webview_tab_view_handle_tab_change(): tab view not yet rooted for change with %i created, %i deleted, %i updated", change.created.size(), change.deleted.size(), change.updated.size());
    //     change_handler(false);
    // }
    // else
    // {
    //     orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    //     global_core_api->get_setting(
    //         profile_id,
    //         orion::settings::tabs::when_opening_link_in_new_tab_make_it_active,
    //         [change_handler = std::move(change_handler)](orion::GetSettingReply<bool> reply)
    //         {
    //             VERIFY_LOG(reply.err);
    //             change_handler(reply.value);
    //         });
    // }
    change_handler();
}

static void
orion_webview_tab_view_init_from_tabs(OrionWebviewTabView* view, const std::vector<const std::vector<orion::TabDto>*>& tabs, orion::TabId selected_tab)
{
    std::vector<orion::TabId> existing_ids{};
    int n_pages = adw_tab_view_get_n_pages(view->tab_view);
    for(int i = 0; i<n_pages; i++)
    {
        OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(adw_tab_page_get_child(adw_tab_view_get_nth_page(view->tab_view, i)));
        existing_ids.push_back(orion_webview_tab_container_get_id(container));
    }
    g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_page_selected, NULL);
    g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_tab_view_page_attached, NULL);
    g_signal_handlers_block_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)sync_selected_page_to_backend, NULL);
    for(const std::vector<orion::TabDto>* val : tabs)
    {
        for(const orion::TabDto& tab : *val)
        {
            auto it = std::find(existing_ids.cbegin(), existing_ids.cend(), tab.id);
            if(it == existing_ids.cend())
            {
                const bool is_selected = (tab.id == selected_tab);
                orion_webview_tab_view_load_tab_from_dto(
                    view, tab, is_selected, /*animate_open=*/false, /*lazy_restore=*/!is_selected);
                existing_ids.push_back(tab.id);
            }
            else
            {
                orion::log_error("received duplicate tab when initialising tab view from backend");
            }
        }
    }
    g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_page_selected, NULL);
    g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_tab_view_page_attached, NULL);
    g_signal_handlers_unblock_matched(view->tab_view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)sync_selected_page_to_backend, NULL);
    if (adw_tab_view_get_selected_page(view->tab_view) != nullptr)
    {
        on_page_selected(view->tab_view, nullptr, view);
    }
}

static void
orion_webview_tab_view_set_uri(OrionWebviewTabView* view, orion::Uri uri)
{
    //view->cpp_data->uri = orion::Uri::parse_strict("https://datatracker.ietf.org/doc/html/rfc3986#appendix-B");
    view->cpp_data.uri = uri;
    g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_URI]);
}

static void
orion_webview_tab_view_set_title(OrionWebviewTabView* view, std::string title)
{
    view->cpp_data.title = title;
    g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_TITLE]);
}

static void
orion_webview_tab_view_set_is_tab_group(OrionWebviewTabView* view, bool is_tab_group)
{
    if(view->is_tab_group != is_tab_group)
    {
        view->is_tab_group = is_tab_group;
        g_object_notify_by_pspec(G_OBJECT(view), obj_properties[PROP_IS_TAB_GROUP]);

        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(view)));
        if(!win) return;

        int n_pinned = adw_tab_view_get_n_pinned_pages(view->tab_view);
        //drops all now invalidated pinned tabs
        for(int i = 0; i<n_pinned; i++)
        {
            orion_webview_tab_view_force_close_page_silent(view, adw_tab_view_get_nth_page(view->tab_view, 0));
        }

        if(is_tab_group)
        {
            //inits itself with shared pinned tabs
            orion::gtk::WeakRefWrapper view_weak(view);
            orion::WindowId window_id = main_window_get_window_id(win);
            orion::ProfileId profile_id = main_window_get_current_profile_id(win);

            global_core_api->get_windows({window_id}, [view_weak,profile_id](orion::GetWindowsReply reply){
                VERIFY_LOG(reply.err);

                if (reply.windows.size()<1) return;
                const orion::WindowDto& window = reply.windows.at(0);

                global_core_api->get_shared_pinned_tabs_window_id(profile_id,
                    [view_weak,window](orion::GetSharedPinnedTabsWindowIdReply reply){

                    VERIFY_LOG(reply.err);

                    orion::GetTabIdsQuery query{};
                    query.window_id = reply.window_id;
                    global_core_api->get_tab_ids(query, [view_weak,window](orion::GetTabIdsReply reply){
                        VERIFY_LOG(reply.err);

                        global_core_api->get_tabs(reply.ids, [view_weak,window](orion::GetTabsReply reply){
                            VERIFY_LOG(reply.err);

                            std::vector<orion::TabDto>& shared_pinned_tabs = reply.tabs;
                            if (window.is_private) {
                                // In private windows, we do not want to show shared pinned tabs at all, ignore them
                                shared_pinned_tabs.clear();
                            }
                            
                            auto view_strong = view_weak.lock();
                            if(!view_strong) return;
                            OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());
                            orion_webview_tab_view_init_from_tabs(view, {&shared_pinned_tabs}, orion::TabId(0));
                        });
                    });
                });
            });
        }
    }
}

void
orion_webview_tab_view_load_from_backend(
    OrionWebviewTabView* view, orion::WindowId window_id, orion::ProfileId profile_id, DoneCallback done_cb,
    void* user_data)
{
    orion::log_verbose("orion_webview_tab_view_load_from_backend: window_id=%d", window_id);
    orion::gtk::WeakRefWrapper view_weak(view);
    global_core_api->get_shared_pinned_tabs_window_id(
        profile_id,
        [window_id,view_weak,done_cb=std::move(done_cb),user_data](orion::GetSharedPinnedTabsWindowIdReply reply){

        VERIFY_LOG(reply.err);
        auto pinned_tabs_window_id = reply.window_id;

        global_core_api->get_windows(
            {window_id},
            [pinned_tabs_window_id,window_id,view_weak,done_cb=std::move(done_cb),user_data]
            (orion::GetWindowsReply reply){

            VERIFY_LOG(reply.err);

            auto view_strong = view_weak.lock();
            if (!view_strong) return;
            OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

            if(reply.windows.size()<1) return;
            const orion::WindowDto& window = reply.windows.at(0);
            orion_webview_tab_view_set_is_tab_group(view, window.is_tab_group);
            orion::TabId selected_tab = window.selected_tab_id;
            orion::GetTabIdsQuery query{};
            query.window_id = window_id;

            global_core_api->get_tabs_by_query(
                query,
                [view_weak,selected_tab,pinned_tabs_window_id,window_id,done_cb=std::move(done_cb),user_data,
                 window]
                (orion::GetTabsReply reply){

                VERIFY_LOG(reply.err);

                for(auto& tab : reply.tabs)
                {
                    orion::log_verbose("orion_webview_tab_view_load_from_backend cb: tab_id=%li", tab.id.value);
                }

                auto view_strong = view_weak.lock();
                if (!view_strong) return;
                OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

                if(view->is_tab_group)
                {
                    // This window is Unsaved Tab Group.
                    orion::GetTabIdsQuery query{};
                    query.window_id = pinned_tabs_window_id;
                    std::vector<orion::TabDto> tabs = reply.tabs;
                    global_core_api->get_tabs_by_query(
                        query,
                        [view_weak,selected_tab,pinned_tabs_window_id,window_id,tabs=std::move(tabs),
                         done_cb=std::move(done_cb),user_data,window]
                        (orion::GetTabsReply reply){

                        VERIFY_LOG(reply.err);

                        std::vector<orion::TabDto>& shared_pinned_tabs = reply.tabs;
                        
                        for(auto& t : shared_pinned_tabs)
                        {
                            orion::log_verbose("shared pinned tab obtained with id: %li", t.id.value);
                        }

                        if (window.is_private) {
                            // In private windows, we do not want to show shared pinned tabs at all, ignore them
                            shared_pinned_tabs.clear();
                        }

                        auto view_strong = view_weak.lock();
                        if (!view_strong) return;
                        OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

                        // If selected_tab points to a pinned tab, fall back to the first non-pinned tab
                        orion::TabId effective_selected_tab = selected_tab;
                        bool selected_is_pinned = false;
                        for (const auto& t : shared_pinned_tabs) {
                            if (t.id == selected_tab && t.is_pinned) {
                                selected_is_pinned = true;
                                break;
                            }
                        }
                        if (selected_is_pinned || selected_tab.value == 0) {
                            // Pick the first non-pinned tab from the window's own tabs
                            if (!tabs.empty()) {
                                effective_selected_tab = tabs.front().id;
                            }
                        }

                        orion_webview_tab_view_init_from_tabs(
                            view, {&tabs, &shared_pinned_tabs}, effective_selected_tab
                        );
                        if(view->cpp_data.tabs_change_observer.has_value())
                        {
                            global_core_api->tabs_change().remove_observer(
                                view->cpp_data.tabs_change_observer.value()
                            );
                        }
                        view->cpp_data.tabs_change_observer = global_core_api->tabs_change().add_observer(
                            [view_weak,pinned_tabs_window_id,window_id,window](const orion::TabsChange& change){

                            //TODO: handle deleted, created and seq num updated tabs
                            auto view_strong = view_weak.lock();
                            if (!view_strong) return;
                            OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

                            std::vector<orion::WindowId> window_ids = {window_id};
                            if(view->is_tab_group && !window.is_private) {
                                window_ids.push_back(pinned_tabs_window_id);
                            }

                            orion_webview_tab_view_handle_tab_change(view, change, window_ids);
                        });
                        if (done_cb) {
                            done_cb(user_data);
                        }
                    });
                }
                else
                {
                    // This is window is Saved Window (Saved Tab Group).
                    // Do not select the first non-pinned tab (in similar way it is done in Unsaved Tab
                    // Group window), instead, always select the tab which is marked as the selected one.

                    orion_webview_tab_view_init_from_tabs(view, {&(reply.tabs)}, selected_tab);
                    if(view->cpp_data.tabs_change_observer.has_value())
                    {
                        global_core_api->tabs_change().remove_observer(
                            view->cpp_data.tabs_change_observer.value()
                        );
                    }
                    view->cpp_data.tabs_change_observer = global_core_api->tabs_change().add_observer(
                        [view_weak,pinned_tabs_window_id,window_id](const orion::TabsChange& change){

                        //TODO: handle deleted, created and seq num updated tabs
                        auto view_strong = view_weak.lock();
                        if (!view_strong) return;
                        OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());
                        
                        std::vector<orion::WindowId> window_ids = {window_id};
                        if(view->is_tab_group) window_ids.push_back(pinned_tabs_window_id);

                        orion_webview_tab_view_handle_tab_change(view, change, window_ids);
                    });

                    if (done_cb) {
                        done_cb(user_data);
                    }
                }
            });

            if(view->cpp_data.windows_change_observer.value)
            {
                global_core_api->windows_change().remove_observer(view->cpp_data.windows_change_observer);
            }
            view->cpp_data.windows_change_observer = global_core_api->windows_change().add_observer(
                [window_id,view_weak](const orion::WindowsChange& change){

                auto view_strong = view_weak.lock();
                if (!view_strong) return;
                OrionWebviewTabView* view = ORION_WEBVIEW_TAB_VIEW(view_strong.get());

                for (const orion::WindowDto& window : change.updated) {
                    if (window_id != window.id) continue;
                    
                    if (change.updated_selected_tab_id) {
                        orion::log_verbose(
                            "orion_webview_tab_view_map: window_id=%lld selected_tab_id changed to %lld",
                            window.id.value, window.selected_tab_id.value
                        );

                        AdwTabPage* page = orion_webview_tab_view_get_page_with_tab_id(
                            view, window.selected_tab_id
                        );
                        if (!page) {
                            orion::log_verbose(
                                "orion_webview_tab_view_map: window_id=%lld selected_tab_id=%lld not found",
                                window.id.value, window.selected_tab_id.value
                            );
                            return;
                        }
                        orion_webview_tab_view_set_selected_page_silent(view, page);
                    }
                    if(change.updated_is_tab_group)
                    {
                        orion_webview_tab_view_set_is_tab_group(view, change.updated.at(0).is_tab_group);
                    }
                }
            });
        });
    });
}

// called when the widget is hidden (by calling gtk_widget_set_visibility for example)
static void
orion_webview_tab_view_unmap(GtkWidget* widget, gpointer /*user_data*/)
{
    orion::log_verbose("orion_webview_tabview: orion_webview_tab_view_unmap: widget=%p", widget);
    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(widget);
    if (self->sync_selected_page_timer_id != 0)
    {
        g_source_remove(self->sync_selected_page_timer_id);
        self->sync_selected_page_timer_id = 0;
        flush_selected_page_to_backend(self);
    }
    g_clear_handle_id(&self->focus_address_fallback_timer_id, g_source_remove);
    // do not disconnect from other signals or observers here, we still want to get notified
    // even when the widget is hidden
}

static void
orion_webview_tab_view_on_unmap_after(GtkWidget* widget, gpointer /*user_data*/)
{
    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(widget);
    if (self->disposing || !self->tab_view) return;
    if (AdwTabPage* page = adw_tab_view_get_selected_page(self->tab_view)) {
        GtkWidget* child = adw_tab_page_get_child(page);
        if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
            if (OrionWebviewTabContent* content =
                    orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(child))) {
                orion_webview_tab_content_mark_active(content);
                orion_webview_tab_content_flush_pending_persistence(content);
            }
        }
    }
    reschedule_idle_tab_sweep();
}

static void
orion_webview_tab_view_on_map_after(GtkWidget* widget, gpointer /*user_data*/)
{
    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(widget);
    if (self->disposing || !self->tab_view) return;
    GtkRoot* root = gtk_widget_get_root(widget);
    const bool overview_active =
        (root && MAIN_IS_WINDOW(root) &&
         main_window_is_tab_overview_active_or_closing(MAIN_WINDOW(root)));
    if (!overview_active) {
        if (AdwTabPage* page = adw_tab_view_get_selected_page(self->tab_view)) {
            GtkWidget* child = adw_tab_page_get_child(page);
            if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                if (OrionWebviewTabContent* content =
                        orion_webview_tab_container_ensure_content_attached(ORION_WEBVIEW_TAB_CONTAINER(child))) {
                    orion_webview_tab_content_mark_active(content);
                    if (orion_webview_tab_content_needs_wake(content)) {
                        orion_webview_tab_content_wake(content);
                    }
                }
            }
        }
    }
    reschedule_idle_tab_sweep();
}

OrionWebviewTabView*
orion_webview_tab_view_new()
{
    OrionWebviewTabView* tab_view = ORION_WEBVIEW_TAB_VIEW(g_object_new(ORION_WEBVIEW_TAB_VIEW_TYPE, NULL));
    //gtk_widget_set_name(GTK_WIDGET(tab_view), "tab-view"); // should not be needed
    gtk_widget_set_hexpand(GTK_WIDGET(tab_view), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(tab_view), TRUE);
    gtk_widget_set_halign(GTK_WIDGET(tab_view), GTK_ALIGN_FILL);
    return tab_view;
}

static void
orion_webview_tab_view_finalize(GObject* object)
{
    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(object);

    std::destroy_at(&self->cpp_data);
    orion::log_verbose("orion_webview_tab_view_finalize: self=%p", self);

    G_OBJECT_CLASS(orion_webview_tab_view_parent_class)->finalize(object);
}

static void
orion_webview_tab_view_dispose(GObject* object)
{
    orion::log_verbose("orion_webview_tab_view_dispose: object=%p", object);

    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(object);
    self->disposing = true;
    unregister_tab_view_for_idle_sweep(self);
    if (self->sync_selected_page_timer_id != 0)
    {
        g_source_remove(self->sync_selected_page_timer_id);
        self->sync_selected_page_timer_id = 0;
        flush_selected_page_to_backend(self);
    }
    g_clear_handle_id(&self->focus_address_fallback_timer_id, g_source_remove);
    if(self->cpp_data.tabs_change_observer.has_value())
    {
        global_core_api->tabs_change().remove_observer(self->cpp_data.tabs_change_observer.value());
        self->cpp_data.tabs_change_observer.reset();
    }

    global_core_api->windows_change().clear_observer(&self->cpp_data.windows_change_observer);
    
    if (self->back_button)
    {
        g_signal_handlers_disconnect_by_data(self->back_button, self);
        self->back_button = NULL;
    }
    if (self->reload_button)
    {
        g_signal_handlers_disconnect_by_data(self->reload_button, self);
        self->reload_button = NULL;
    }
    if (self->forward_button)
    {
        g_signal_handlers_disconnect_by_data(self->forward_button, self);
        self->forward_button = NULL;
    }
    G_OBJECT_CLASS(orion_webview_tab_view_parent_class)->dispose(object);
}

static void
orion_webview_tab_view_init(OrionWebviewTabView* self)
{
    std::construct_at(&self->cpp_data);
    
    g_type_ensure(ORION_WEBVIEW_TAB_CONTENT_TYPE);

    self->tab_view = adw_tab_view_new();
    adw_bin_set_child(ADW_BIN(self), GTK_WIDGET(self->tab_view));
    adw_tab_view_set_shortcuts(self->tab_view, ADW_TAB_VIEW_SHORTCUT_NONE);

    g_signal_connect_data(self->tab_view, "notify::selected-page", G_CALLBACK(on_page_selected), self, NULL, G_CONNECT_AFTER);  
    g_signal_connect_data(self->tab_view, "notify::selected-page", G_CALLBACK(sync_selected_page_to_backend), self, NULL, G_CONNECT_AFTER); 
    g_signal_connect(self->tab_view, "close-page", G_CALLBACK(on_tab_view_close_page), self);
    g_signal_connect(self->tab_view, "create-window", G_CALLBACK(on_tab_view_create_window), self);
    g_signal_connect_after(self->tab_view, "page-attached", G_CALLBACK(on_tab_view_page_attached), self);
    g_signal_connect_after(self->tab_view, "page-attached", G_CALLBACK(on_audio_aggregate_page_attached), self);
    g_signal_connect(self->tab_view, "page-detached", G_CALLBACK(on_audio_aggregate_page_detached), self);
    g_signal_connect(self, "unmap", G_CALLBACK(orion_webview_tab_view_unmap), NULL);
    g_signal_connect_after(self, "unmap", G_CALLBACK(orion_webview_tab_view_on_unmap_after), NULL);
    g_signal_connect_after(self, "map", G_CALLBACK(orion_webview_tab_view_on_map_after), NULL);
    g_signal_connect(self->tab_view, "setup-menu", G_CALLBACK(on_tab_view_setup_menu), self);

    GMenu* menu = g_menu_new();
    defer([menu]{ g_object_unref(menu); });
    adw_tab_view_set_menu_model(self->tab_view, G_MENU_MODEL(menu));

    register_tab_view_for_idle_sweep(self);
}
static void
orion_webview_tab_view_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(object);

    switch (prop_id) {
        case PROP_IS_TAB_GROUP:
            orion_webview_tab_view_set_is_tab_group(self, g_value_get_boolean(value));
            break;
        case PROP_TITLE:
        {
            std::string title;
            const char* string = g_value_get_string(value);
            if(string) title = string;
            orion_webview_tab_view_set_title(self, title);
            break;
        }
        case PROP_URI:
        {
            const gchar* text = g_value_get_string(value);
            std::string text_str = text ? text : "";

            orion_webview_tab_view_set_uri(self, orion::Uri::parse_strict(text_str.c_str()));
            orion::log_verbose("orion_webview_tab_view_set_property: uri=%s", text_str.c_str());
            break;
        }
        case PROP_IS_READERABLE:
            self->is_readerable = g_value_get_boolean(value);
            g_object_notify_by_pspec(object, pspec);
            break;
        case PROP_READER_MODE_ENABLED:
            self->reader_mode_enabled = g_value_get_boolean(value);
            //orion::log_debug("reader enabled: %s", self->reader_mode_enabled?"true":"false");
            g_object_notify_by_pspec(object, pspec);
            break;
        case PROP_TLS_STATUS:
            break;
        case PROP_BACK_LIST:
            break;
        case PROP_FORWARD_LIST:
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_webview_tab_view_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionWebviewTabView* self = ORION_WEBVIEW_TAB_VIEW(object);

    switch (prop_id) {
        case PROP_IS_TAB_GROUP:
            g_value_set_boolean(value, self->is_tab_group);
            break;
        case PROP_TITLE:
            g_value_set_string(value, self->cpp_data.title.c_str());
            break;
        case PROP_URI:
        {
            const char* return_val = self->cpp_data.uri.uri().c_str();
            if(return_val) g_value_set_string(value, return_val);
            else g_value_set_string(value, "");
            break;
        }
        case PROP_IS_READERABLE:
            g_value_set_boolean(value, self->is_readerable);
            break;
        case PROP_READER_MODE_ENABLED:
            g_value_set_boolean(value, self->reader_mode_enabled);
            break;
        case PROP_CAN_GO_BACK:
            g_value_set_boolean(value, orion_webview_tab_view_can_go_back(self));
            break;
        case PROP_CAN_GO_FORWARD:
            g_value_set_boolean(value, orion_webview_tab_view_can_go_forward(self));
            break;
        case PROP_ANY_TAB_PLAYING_AUDIO:
            g_value_set_boolean(value, self->any_tab_playing_audio);
            break;
        case PROP_ANY_TAB_PLAYING_AUDIO_UNMUTED:
            g_value_set_boolean(value, self->any_tab_playing_audio_unmuted);
            break;
        case PROP_TLS_STATUS:
            g_value_set_int64(value, gint64(orion_webview_tab_view_get_tls_status(self)));
            break;
        case PROP_BACK_LIST:
            g_value_take_boxed(value, orion_webview_tab_view_get_back_list(self));
            break;
        case PROP_FORWARD_LIST:
            g_value_take_boxed(value, orion_webview_tab_view_get_forward_list(self));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_webview_tab_view_class_init(OrionWebviewTabViewClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = orion_webview_tab_view_finalize;
    object_class->dispose = orion_webview_tab_view_dispose;
    object_class->set_property = orion_webview_tab_view_set_property;
    object_class->get_property = orion_webview_tab_view_get_property;
    obj_properties[PROP_IS_TAB_GROUP] = 
        g_param_spec_boolean(
            "is-tab-group",
            NULL,
            NULL,
            true,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_TITLE] = 
        g_param_spec_string(
            "title",
            NULL,
            NULL,
            "",
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_URI] = 
        g_param_spec_string(
            "uri",
            NULL,
            NULL,
            "",
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_IS_READERABLE] = 
        g_param_spec_boolean(
            "is-readerable",
            NULL,
            NULL,
            FALSE,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_READER_MODE_ENABLED] = 
        g_param_spec_boolean(
            "reader-mode-enabled",
            NULL,
            NULL,
            FALSE,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_CAN_GO_BACK] = 
        g_param_spec_boolean(
            "can-go-back",
            NULL,
            NULL,
            FALSE,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_CAN_GO_FORWARD] =
        g_param_spec_boolean(
            "can-go-forward",
            NULL,
            NULL,
            FALSE,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_ANY_TAB_PLAYING_AUDIO] =
        g_param_spec_boolean(
            "any-tab-playing-audio",
            NULL,
            NULL,
            FALSE,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_ANY_TAB_PLAYING_AUDIO_UNMUTED] =
        g_param_spec_boolean(
            "any-tab-playing-audio-unmuted",
            NULL,
            NULL,
            FALSE,
            GParamFlags(G_PARAM_STATIC_STRINGS | G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY));
    obj_properties[PROP_TLS_STATUS] =
        g_param_spec_int64(
            "tls-status",
            NULL,
            NULL,
            INT64_MIN,
            INT64_MAX,
            gint64(orion::TlsStatus::none),
            GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_BACK_LIST] = 
        g_param_spec_boxed(
            "back-list",
            NULL,
            NULL,
            APP_TYPE_BACK_FORWARD_LIST,
            GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_FORWARD_LIST] =
        g_param_spec_boxed("forward-list",
            NULL,
            NULL,
            APP_TYPE_BACK_FORWARD_LIST,
            GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, N_PROPS, obj_properties);
}

//endregion
