#define ENABLE_VERBOSE_LOGS 0

#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <ctime>
#include <functional>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <sys/random.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include <common/src/uri.h>
#include <common/src/log.h>
#include <common/src/defer.h>
#include <common/src/string_util.h>
#include <core/settings.h>
#include <core/scripts/edit_text_on_page_scripts.h>
#include <core/scripts/allow_copy_and_paste_scripts.h>

#include "app.h"

#include "orion_webview_tab_content.h"
#include "orion_webview_tab_container.h"

#include "util/click_util.h"
#include "util/image_util.h"
#include "util/favicon_util.h"
#include "util/custom_uri_util.h"
#include "util/menu_util.h"
#include "util/dialog_util.h"
#include "util/action_util.h"
#include "util/css_util.h"
#include "util/jsc_util.h"
#include "util/text_util.h"
#include "util/uri_util.h"
#include "util/mpris_service.h"
#include "util/power_efficiency.h"

#include "data_item/back_forward_list.h"

#include "window/main_window/main_window.h"
#include "window/search_recommendations.h"
#include "window/fill_password_dialog.h"
#include "window/remember_password_dialog.h"
#include "window/update_password_dialog.h"
#include "window/visit_unsecure_website_dialog.h"
#include "platform/user_auth/user_auth.h"
#include "action/main_window/action.h"
#include "content_block/embedded_filter_lists.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#include "orion_webkit_webview.h"
#include "webextensions/webview_factory_host.h"
#include "scripts/autofill_scripts.h"
#include "scripts/safeguard_scripts.h"
#include "scripts/find_selection_scripts.h"
#include "scripts/console_redirect_scripts.h"
#include "scripts/page_tweaks_scripts.h"
#include <jsc/jsc.h>
#endif

#define READER_MODE_TRANSITION_DURATION_US 300000
#define EDIT_TEXT_ON_PAGE_WORLD "edit-text-on-page-world"
#define AUTOFILL_WORLD "autofill-world"
#define CONSOLE_REDIRECT_WORLD "console-redirect-world"

extern void orion_webview_tab_view_reschedule_idle_sweep();

namespace {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    struct TransparentStringHash {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
        size_t operator()(const std::string& s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    static std::string_view
    extract_raw_host_from_uri(std::string_view uri) noexcept
    {
        const size_t scheme_end = uri.find("://");
        if (scheme_end == std::string_view::npos) {
            return {};
        }
        const size_t auth_start = scheme_end + 3;
        if (auth_start >= uri.size()) {
            return {};
        }
        const size_t auth_end = uri.find_first_of("/?#", auth_start);
        std::string_view auth = (auth_end == std::string_view::npos)
            ? uri.substr(auth_start)
            : uri.substr(auth_start, auth_end - auth_start);
        if (const size_t at = auth.rfind('@'); at != std::string_view::npos) {
            auth.remove_prefix(at + 1);
        }
        if (auth.empty()) {
            return {};
        }
        if (auth.front() == '[') {
            const size_t close = auth.find(']');
            return close != std::string_view::npos ? auth.substr(0, close + 1) : auth;
        }
        if (const size_t colon = auth.find(':'); colon != std::string_view::npos) {
            return auth.substr(0, colon);
        }
        return auth;
    }

    // Per-profile in-memory auto-reader settings cache synchronized via CoreApi::settings_change().
    // Eliminates disk-thread SQLite queries on every navigation when checking readerEpoch.
    struct ProfileReaderModeEntry {
        bool ready = false;
        bool warming = false;
        orion::settings::ReaderModeWebsiteSetting global_reader_mode =
            orion::settings::websites::enable_reader_mode_default_setting_for_all_websites.default_value();
        std::unordered_map<std::string, orion::settings::ReaderModeWebsiteSetting> site_reader_mode;
        std::vector<std::function<void()>> pending_callbacks;
    };

    struct ReaderModeCacheRegistry {
        std::unordered_map<int64_t, std::shared_ptr<ProfileReaderModeEntry>> profiles;
        orion::ObserverId settings_observer_id{0};
    };

    static ReaderModeCacheRegistry&
    reader_mode_cache_registry()
    {
        static auto* reg = new ReaderModeCacheRegistry();
        return *reg;
    }

    static std::string
    parse_reader_website_domain_from_key(std::string_view key)
    {
        constexpr std::string_view kPrefix = "settings::website::specific::";
        constexpr std::string_view kSuffix = "::enable_reader_mode";
        if (!key.starts_with(kPrefix) || !key.ends_with(kSuffix) ||
            key.size() <= kPrefix.size() + kSuffix.size()) {
            return {};
        }
        return std::string(key.substr(kPrefix.size(), key.size() - kPrefix.size() - kSuffix.size()));
    }

    static void
    refresh_site_reader_mode_map(
        orion::ProfileId profile_id,
        std::shared_ptr<ProfileReaderModeEntry> entry,
        std::function<void()> on_done = {})
    {
        orion::GetAllValuesForWebsiteSettingQuery q{};
        q.profile_id = profile_id;
        q.key_name = orion::settings::website::specific::enable_reader_mode.key_name();
        global_core_api->get_all_values_for_website_setting(
            q,
            [entry = std::move(entry), on_done = std::move(on_done)]
            (orion::GetAllValuesForWebsiteSettingReply reply) {
                defer([&on_done] {
                    if (on_done) on_done();
                });
                VERIFY_LOG(reply.err);
                std::unordered_map<std::string, orion::settings::ReaderModeWebsiteSetting> updated;
                updated.reserve(reply.settings.size());
                for (const auto& raw : reply.settings) {
                    std::string domain = parse_reader_website_domain_from_key(raw.key);
                    if (domain.empty()) continue;
                    orion::settings::ReaderModeWebsiteSetting val{};
                    if (!orion::settings::unmarshal_value(raw.value, &val) &&
                        val != orion::settings::ReaderModeWebsiteSetting::not_set) {
                        updated.emplace(std::move(domain), val);
                    }
                }
                entry->site_reader_mode = std::move(updated);
            });
    }

    static void
    ensure_reader_mode_observer_registered()
    {
        auto& reg = reader_mode_cache_registry();
        if (reg.settings_observer_id != orion::ObserverId(0) || !global_core_api) {
            return;
        }
        reg.settings_observer_id = global_core_api->settings_change().add_observer(
            [](const orion::SettingsChange& change) {
                auto& r = reader_mode_cache_registry();
                const std::string global_reader_key =
                    orion::settings::websites::enable_reader_mode_default_setting_for_all_websites.key();

                for (const auto& sc : change.updated) {
                    auto it = r.profiles.find(sc.profile_id.value);
                    if (it == r.profiles.end()) continue;
                    const auto& entry = it->second;

                    if (sc.key == global_reader_key) {
                        orion::settings::ReaderModeWebsiteSetting val{};
                        if (!orion::settings::unmarshal_value(sc.new_value, &val)) {
                            entry->global_reader_mode = val;
                        }
                    } else if (std::string domain = parse_reader_website_domain_from_key(sc.key);
                               !domain.empty()) {
                        orion::settings::ReaderModeWebsiteSetting val{};
                        if (!orion::settings::unmarshal_value(sc.new_value, &val)) {
                            if (val == orion::settings::ReaderModeWebsiteSetting::not_set) {
                                entry->site_reader_mode.erase(domain);
                            } else {
                                entry->site_reader_mode[domain] = val;
                            }
                        }
                        refresh_site_reader_mode_map(sc.profile_id, entry);
                    }
                }
            });
    }

    static std::shared_ptr<ProfileReaderModeEntry>
    get_or_warm_profile_reader_mode_cache(orion::ProfileId profile_id)
    {
        ensure_reader_mode_observer_registered();
        auto& reg = reader_mode_cache_registry();
        auto& entry = reg.profiles[profile_id.value];
        if (!entry) {
            entry = std::make_shared<ProfileReaderModeEntry>();
        }
        if (entry->ready || entry->warming || !global_core_api) {
            return entry;
        }

        entry->warming = true;
        auto remaining = std::make_shared<int>(2);
        auto on_part_done = [entry, remaining]() {
            if (--(*remaining) == 0) {
                entry->warming = false;
                entry->ready = true;
                auto callbacks = std::move(entry->pending_callbacks);
                entry->pending_callbacks.clear();
                for (auto& cb : callbacks) {
                    cb();
                }
            }
        };

        global_core_api->get_setting(
            profile_id,
            orion::settings::websites::enable_reader_mode_default_setting_for_all_websites,
            [entry, on_part_done](orion::GetSettingReply<orion::settings::ReaderModeWebsiteSetting> reply) {
                defer([on_part_done] { on_part_done(); });
                VERIFY_LOG(reply.err);
                entry->global_reader_mode = reply.value;
            });

        refresh_site_reader_mode_map(profile_id, entry, on_part_done);
        return entry;
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

    struct CppWrapper {
        orion::settings::Font prev_font_name;
        //NOTE: logic surrounding epoch: every page load (injection at end), pageShow event produces a UUID epoch message (check reader_epoch_scripts.cpp)
        //we attempt to eval javascript against that epoch that scrapes page for reader mode data, early exits if it ends up running against wrong epoch (check auto_reader.js, check_reader_mode())
        //we then send a message with epoch and readerData to handle_reader_data_received(), that checks against stale data by comparing against epoch known about in ui
        //preventing data from previously loaded site from overwriting data for next loaded site
        //we can never receive data newer than currently known epoch, if we end up running against new epoch because of settings change,
        //that operation gets discarded based on epoch mismatch and the newly received epoch forces a rerun
        std::string current_reader_epoch;

        uint find_total_matches = 0;
        uint find_current_match_index = 0;
        bool find_wrap_around = false;
    };
}

struct _OrionWebviewTabContent
{
	GtkWidget parent;

    //page content

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    //Contains OrionWebkitWebview
    WebKitWebView* content_webview;

    WebKitWebView* reader_mode_webview; //lazy initialized

    gboolean web_inspector_is_visible;
    gint64 animation_start_time;
    gboolean start_animation_on_next_frame;
    guint anim_cb_id;
    gboolean reader_mode_is_shown;
    float reader_mode_upwards_coverage;
    gboolean last_webview_page_was_readered;
    gboolean webview_is_reader_mode_enabled;

    WebKitUserScript* prev_reader_template_script;
    WebKitUserScript* prev_reader_init_script;
    GtkExpressionWatch* reader_template_script_watch;
    gboolean reader_mode_template_script_invalid;

    std::function<void(guint, gboolean)> find_result_callback;
    // webkit_find_controller_search_next/_previous also emit found-text/failed-to-find-text,
    // but with match_count hardcoded to 1 (WebKit only fully (re)counts matches on a plain
    // search() call, see FindController::updateFindUIAfterPageScroll). Set right before calling
    // search_next/search_previous so the handler can ignore that bogus count.
    gboolean find_suppress_next_result_callback;
    gboolean showing_tls_error_page;
    std::unordered_set<std::string> current_page_resource_domains;
    std::unordered_set<std::string, TransparentStringHash, std::equal_to<>> current_page_seen_resource_hosts;
#endif

    //logic data

    orion::TabId id;
    //These should only ever be used in webview_constructed
    std::optional<orion::TabDto> dto;
    std::optional<orion::Uri> uri;
    GIcon* icon;
    gboolean is_suspended;
    gboolean is_lazy_unloaded;
    gboolean webview_request_in_flight;
    gboolean suppress_next_history_entry;
    gboolean web_process_terminated;
    gboolean has_committed_load;
    gboolean attempted_bf_restore;
    gboolean pending_reload;
    gboolean pending_reload_bypass_cache;
    gint64 last_active_monotonic_us;
    guint persist_state_timer_id;
    gboolean persist_state_dirty;

    gboolean already_initialized;
    std::vector<orion::TabBackForwardListEntryDto> custom_uris_back_forward_list;
    //indexes go from 1 to back_forward_list_len, 0 is an unset state caused by tab creation
    int64_t current_back_forward_index; //gets incremented in load_uri when dealing with custom scheme, decremented in go back
    int64_t webview_current_back_forward_index; //reflects where in the custom back forward list the webview currently is
    int64_t back_forward_list_len; //changes when loading a new page (load_uri, load_changed)
    guint prev_webkit_forward_list_len;
    gboolean is_on_custom_widget; // is Start Page?
    gboolean is_readerable;
    gboolean next_load_finished_should_show_webview;
    gboolean show_favicons_inside_tabs;
    orion::ObserverId show_favicons_inside_tabs_observer;
    gboolean always_show_website_titles_in_tabs;
    orion::ObserverId always_show_website_titles_in_tabs_observer;
    orion::ObserverId settings_observer;
    std::string title;

    gboolean is_loading;
    gboolean is_playing_audio;
    gboolean is_muted;
    gboolean is_capturing_camera;
    gboolean is_capturing_microphone;
    gboolean is_capturing_display;
    gboolean is_capturing_media;

    gboolean is_login_pending;
    std::string login_url;
    bool is_autofill_popover_showing;
    GtkPopover* autofill_popover;
    uint64_t autofill_request_gen;
    bool is_initial_load;
    bool reader_mode_enabled;

    std::vector<std::string> blocked_popup_urls;

    GtkWidget* current_widget;
    GtkWidget* outgoing_custom_widget;
    float outgoing_custom_opacity;
    gint64 outgoing_custom_start_us;
    guint outgoing_custom_tick_id;

    gint width;
    gint height;
    bool edit_text_on_page;

    bool element_picker_running;

    GtkExpressionWatch* reader_font_size_index_watch;
    GtkExpressionWatch* reader_font_name_watch;
    GtkExpressionWatch* reader_text_alignment_watch;
    GtkExpressionWatch* reader_background_type_watch;
    GtkExpressionWatch* reader_border_shadow_enabled_watch;
    GtkExpressionWatch* reader_document_width_watch;

    CppWrapper cpp_data;
};

enum {
    PROP_0,
    PROP_ID,
    PROP_TAB_TITLE,
    PROP_ICON,
    PROP_IS_LOADING,
    PROP_IS_SUSPENDED,
    PROP_URI,
    PROP_CAN_GO_BACK,
    PROP_CAN_GO_FORWARD,
    PROP_BLOCKED_POPUPS_COUNT,
    PROP_IS_READERABLE,
    PROP_READER_MODE_ENABLED,
    PROP_IS_PLAYING_AUDIO,
    PROP_IS_MUTED,
    PROP_IS_CAPTURING_CAMERA,
    PROP_IS_CAPTURING_MICROPHONE,
    PROP_IS_CAPTURING_DISPLAY,
    PROP_IS_CAPTURING_MEDIA,
    PROP_TLS_STATUS,
    PROP_BACK_LIST,
    PROP_FORWARD_LIST,
    N_PROPS,
};

static GParamSpec* obj_properties[N_PROPS] = {};

enum {
    SIG_ELEMENT_PICKER_PICK,
    SIG_ELEMENT_PICKER_FAIL,
    SIG_CURRENT_PAGE_RESOURCES_CHANGED,
    N_SIGS,
};

static guint obj_signals[N_SIGS] = {};

const bool show_console_redirect_messages = true;

G_DEFINE_TYPE(OrionWebviewTabContent, orion_webview_tab_content, GTK_TYPE_WIDGET)

using SnapshotCb = void(*)(GBytes* buffer, orion::gtk::WeakRefWrapper content_weak);

struct SnapshotData
{
    SnapshotCb cb{};
    orion::gtk::WeakRefWrapper content_weak;
};
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static void
orion_webview_tab_content_web_view_obtained(OrionWebviewTabContent* self, bool run_constructed = true);
static void orion_webview_tab_content_hide_reader_mode_webview(OrionWebviewTabContent* self);
static void orion_webview_tab_content_show_reader_mode_webview(OrionWebviewTabContent* self);
static void orion_webview_tab_content_check_reader_mode(OrionWebviewTabContent* self);
static void orion_webview_tab_content_reload_internal(OrionWebviewTabContent* content, bool bypass_cache);
static void orion_webview_tab_content_restore_or_load_current_page(
    OrionWebviewTabContent* content, bool bypass_cache, bool was_terminated, bool is_user_reload);
static void orion_webview_tab_content_request_webview(OrionWebviewTabContent* self);
static void page_tweaks_element_blockers_val_cb(gpointer self);
#endif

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

#if defined(__GLIBC__)
static guint s_content_heap_trim_timer_id = 0;

static gboolean
on_content_heap_trim_timer(gpointer /*user_data*/)
{
    s_content_heap_trim_timer_id = 0;
    malloc_trim(0);
    return G_SOURCE_REMOVE;
}
#endif

void orion_webview_schedule_coalesced_heap_trim();

void
orion_webview_schedule_coalesced_heap_trim()
{
#if defined(__GLIBC__)
    if (s_content_heap_trim_timer_id != 0)
    {
        g_source_remove(s_content_heap_trim_timer_id);
    }
    s_content_heap_trim_timer_id = g_timeout_add_seconds_full(
        G_PRIORITY_LOW, 2, on_content_heap_trim_timer, nullptr, nullptr);
#endif
}

static void
maybe_trim_heap()
{
    orion_webview_schedule_coalesced_heap_trim();
}

static void
notify_suspended_state_changed(OrionWebviewTabContent* content)
{
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_SUSPENDED]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_ICON]);
}

static void notify_tls_status(OrionWebviewTabContent* self) {g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_TLS_STATUS]); }

static void
orion_webview_tab_content_set_enable_content_blockers(OrionWebviewTabContent* content, bool enable, bool force_reload = false)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (!webview) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    if (!win) return;
    orion::log_verbose("orion_webview_tab_content_set_enable_content_blockers: enable=%d tab_id=%lld webview=%p",
        enable, content->id.value, webview
    );

    orion::gtk::WeakRefWrapper webview_weak(webview);
    auto& factory = main_window_get_current_webview_factory(win);
    orion::contentblock::reload_webview_filters_using_setting_value_with_cb(&factory, webview, enable,
        force_reload?[webview_weak](){
            auto webview_strong = webview_weak.lock();
            if(webview_strong)
            {
                webkit_web_view_reload_bypass_cache(WEBKIT_WEB_VIEW(webview_strong.get()));
            }
        }:std::function<void()>(nullptr));
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_set_enable_intelligent_tracking_prevention(OrionWebviewTabContent* content, bool enable)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (!webview) return;
    WebKitNetworkSession* network_session = webkit_web_view_get_network_session(webview);
    if (!network_session) return;
    gboolean old_value = webkit_network_session_get_itp_enabled(network_session);
    orion::log_verbose(
        "orion_webview_tab_content_set_enable_intelligent_tracking_prevention: enabled:%d->%d network_session=%p",
        old_value, enable, network_session
    );
    webkit_network_session_set_itp_enabled(network_session, enable);
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_set_block_web_fonts(OrionWebviewTabContent* content, bool block)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (!webview) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    if (!win) return;
    orion::log_verbose("orion_webview_tab_content_set_block_web_fonts: block=%d tab_id=%lld webview=%p",
        block, content->id.value, webview
    );

    auto& factory = main_window_get_current_webview_factory(win);
    orion::contentblock::reload_block_web_fonts_webview_filters_using_website_setting(&factory, webview);
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_set_enable_javascript(OrionWebviewTabContent* content, bool enable)
{
    #if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (!webview) return;

    WebKitSettings* settings = webkit_web_view_get_settings(webview);
    gboolean old_value = webkit_settings_get_enable_javascript(settings);
    orion::log_verbose(
        "orion_webview_tab_content_set_enable_javascript: enabled:%d->%d",
        old_value, enable
    );
    webkit_settings_set_enable_javascript(settings, enable);
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_set_enable_cookies(OrionWebviewTabContent* content, bool enable)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (!webview) return;
    WebKitNetworkSession* network_session = webkit_web_view_get_network_session(webview);
    if (!network_session) return;

    WebKitCookieAcceptPolicy new_policy = enable
        ? WEBKIT_COOKIE_POLICY_ACCEPT_ALWAYS
        : WEBKIT_COOKIE_POLICY_ACCEPT_NEVER;
    WebKitCookieManager* manager = webkit_network_session_get_cookie_manager(network_session);
    webkit_cookie_manager_set_accept_policy(manager, new_policy);
    orion::log_debug(
        "orion_webview_tab_content_set_enable_cookies: enable:%d",
        enable
    );

    if (enable) {
        return;
    }

    // Note that orion_webview_tab_content_get_uri may still return stale data here
    orion::Uri current_uri = orion::Uri::parse_user_input(webkit_web_view_get_uri(webview));
    std::string website = current_uri.authority();

    if (website.empty()) {
        // New Tab: nothing to do
        return;
    }

    struct AsyncData {
        std::string website;
    } *data = new AsyncData{
        .website = website,
    };

    // Delete all website cookies (asynchronously)
    webkit_cookie_manager_get_all_cookies(
        manager,
        NULL, // cancellable
        [](GObject* source, GAsyncResult* result, gpointer user_data){
            AsyncData* data = reinterpret_cast<AsyncData*>(user_data);
            defer([data]{ delete data; });

            WebKitCookieManager* manager = WEBKIT_COOKIE_MANAGER(source);
            GError* error = NULL;
            GList* cookies = webkit_cookie_manager_get_all_cookies_finish(manager, result, &error);
            if (error) {
                defer([error]{ g_error_free(error); });
                orion::log_warning(
                    "orion_webview_tab_content_set_enable_cookies: failed to get cookies for deletion: %s",
                    error->message
                );
                return;
            }
            defer([cookies]{
                g_list_free_full(cookies, [](gpointer cookie){
                    soup_cookie_free(reinterpret_cast<SoupCookie*>(cookie));
                });
            });

            for (GList* iter = cookies; iter != NULL; iter = iter->next) {
                SoupCookie* cookie = reinterpret_cast<SoupCookie*>(iter->data);
                const char* domain = soup_cookie_get_domain(cookie);
                // Skip cookies that do not match the current website
                if (!soup_cookie_domain_matches(cookie, data->website.c_str())) {
                    continue;
                }

                orion::log_verbose("orion_webview_tab_content_set_enable_cookies: deleting cookie '%s' for website '%s'",
                    soup_cookie_get_name(cookie), data->website.c_str()
                );

                webkit_cookie_manager_delete_cookie(
                    manager,
                    cookie,
                    NULL, // cancellable
                    [](GObject* source, GAsyncResult* result, gpointer user_data){
                        WebKitCookieManager* manager = WEBKIT_COOKIE_MANAGER(source);
                        GError* error = NULL;
                        webkit_cookie_manager_delete_cookie_finish(manager, result, &error);
                        if (error) {
                            defer([error]{ g_error_free(error); });
                            orion::log_warning(
                                "orion_webview_tab_content_set_enable_cookies: failed to delete cookie: %s",
                                error->message
                            );
                        }
                    },
                    NULL // user_data
                );
            }
        },
        data // user_data
    );
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
evaluate_edit_text_on_page_script(OrionWebviewTabContent* self, bool enable)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    orion_webview_tab_content_evaluate_javascript(
        self,
        orion::scripts::get_edit_text_on_page_script(enable).c_str(),
        -1,
        EDIT_TEXT_ON_PAGE_WORLD,
        NULL, // source_uri
        NULL, // cancellable
        NULL, // callback
        NULL  // data
    );
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static constexpr int kMaxTabSnapshotWidth = 360;

struct SnapshotEncodeInput
{
    GdkTexture* memory_texture;
    GBytes* pixel_bytes;
    int width;
    int height;
    gsize stride;
};

static void
destroy_snapshot_encode_input(gpointer p)
{
    auto* in = static_cast<SnapshotEncodeInput*>(p);
    if (in->memory_texture)
    {
        g_object_unref(in->memory_texture);
    }
    if (in->pixel_bytes)
    {
        g_bytes_unref(in->pixel_bytes);
    }
    delete in;
}

static void
unref_gbytes_destroy(gpointer p)
{
    if (p)
    {
        g_bytes_unref(static_cast<GBytes*>(p));
    }
}

static void
encode_snapshot_png_thread_func(
    GTask* task,
    gpointer /*source_object*/,
    gpointer task_data,
    GCancellable* /*cancellable*/)
{
    auto* in = static_cast<SnapshotEncodeInput*>(task_data);
    if (!in || in->width <= 0 || in->height <= 0)
    {
        g_task_return_pointer(task, nullptr, nullptr);
        return;
    }

    GBytes* owned_downloaded_bytes = nullptr;
    GBytes* pixel_bytes = in->pixel_bytes;
    gsize stride = in->stride;

    if (!pixel_bytes && in->memory_texture)
    {
        GdkTextureDownloader* downloader = gdk_texture_downloader_new(in->memory_texture);
        gdk_texture_downloader_set_format(downloader, GDK_MEMORY_R8G8B8A8);
        owned_downloaded_bytes = gdk_texture_downloader_download_bytes(downloader, &stride);
        gdk_texture_downloader_free(downloader);
        pixel_bytes = owned_downloaded_bytes;
    }
    defer([owned_downloaded_bytes]{ if (owned_downloaded_bytes) g_bytes_unref(owned_downloaded_bytes); });

    if (!pixel_bytes || stride == 0)
    {
        g_task_return_pointer(task, nullptr, nullptr);
        return;
    }

    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_bytes(
        pixel_bytes,
        GDK_COLORSPACE_RGB,
        TRUE,
        8,
        in->width,
        in->height,
        static_cast<int>(stride));
    if (!pixbuf)
    {
        g_task_return_pointer(task, nullptr, nullptr);
        return;
    }

    if (in->width > kMaxTabSnapshotWidth)
    {
        const double scale = static_cast<double>(kMaxTabSnapshotWidth) / static_cast<double>(in->width);
        const int dst_h = std::max(1, static_cast<int>(std::lround(static_cast<double>(in->height) * scale)));
        GdkPixbuf* scaled = gdk_pixbuf_scale_simple(pixbuf, kMaxTabSnapshotWidth, dst_h, GDK_INTERP_BILINEAR);
        g_object_unref(pixbuf);
        if (!scaled)
        {
            g_task_return_pointer(task, nullptr, nullptr);
            return;
        }
        pixbuf = scaled;
    }

    gchar* png_buf = nullptr;
    gsize png_len = 0;
    GError* err = nullptr;
    if (gdk_pixbuf_save_to_buffer(pixbuf, &png_buf, &png_len, "png", &err, static_cast<char*>(nullptr)))
    {
        GBytes* png_bytes = g_bytes_new_take(png_buf, png_len);
        g_task_return_pointer(task, png_bytes, unref_gbytes_destroy);
    }
    else
    {
        g_clear_error(&err);
        g_task_return_pointer(task, nullptr, nullptr);
    }
    g_object_unref(pixbuf);
}

static void
on_snapshot_png_encoded(GObject* /*source_object*/, GAsyncResult* result, gpointer user_data)
{
    SnapshotData* data = static_cast<SnapshotData*>(user_data);
    defer([data]{ delete data; });

    GBytes* bytes = static_cast<GBytes*>(g_task_propagate_pointer(G_TASK(result), nullptr));
    if (!bytes)
    {
        return;
    }
    defer([bytes]{ g_bytes_unref(bytes); });

    orion::log_verbose("on_snapshot_png_encoded: snapshot size=%zu bytes", g_bytes_get_size(bytes));
    data->cb(bytes, data->content_weak);
}

static void
persist_tab_metadata_and_session_state_now(OrionWebviewTabContent* content)
{
    if (!content) return;
    if (content->persist_state_timer_id != 0)
    {
        g_source_remove(content->persist_state_timer_id);
        content->persist_state_timer_id = 0;
    }
    content->persist_state_dirty = FALSE;
    if (!global_core_api) return;

    orion::UpdateTabQuery tab_query{};
    tab_query.id = content->id;
    std::string current_uri = orion_webview_tab_content_get_uri(content).uri();
    if (!current_uri.empty())
    {
        tab_query.update_uri = true;
        tab_query.uri = current_uri;
    }
    tab_query.update_name = true;
    tab_query.name = orion_webview_tab_content_get_title(content);
    tab_query.update_back_forward_list_index = true;
    tab_query.back_forward_list_index = content->current_back_forward_index;
    tab_query.update_webkit_back_forward_list_index = true;
    tab_query.webkit_back_forward_list_index = content->webview_current_back_forward_index;
    tab_query.update_merged_back_forward_list_length = (content->back_forward_list_len != 0);
    tab_query.merged_back_forward_list_length = content->back_forward_list_len;

    if (content->content_webview)
    {
        WebKitWebViewSessionState* state = webkit_web_view_get_session_state(content->content_webview);
        if (state)
        {
            GBytes* buf = webkit_web_view_session_state_serialize(state);
            webkit_web_view_session_state_unref(state);
            if (buf)
            {
                gsize len = 0;
                uint8_t* start = static_cast<uint8_t*>(g_bytes_unref_to_data(buf, &len));
                if (start && len > 0)
                {
                    tab_query.update_session_state = true;
                    tab_query.session_state.assign(start, start + len);
                }
                g_free(start);
            }
        }
    }

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(content));
    MainWindow* main_window = (root && MAIN_IS_WINDOW(root)) ? MAIN_WINDOW(root) : nullptr;
    orion::gtk::WeakRefWrapper main_window_weak(main_window);

    global_core_api->update_tab(tab_query, [main_window_weak](orion::Error err){
        VERIFY_LOG(err);

        auto main_window_strong = main_window_weak.lock();
        if (!main_window_strong) return;
        MainWindow* mw = MAIN_WINDOW(main_window_strong.get());

        // Refresh bookmarked state of the current web page
        main_window_refresh_bookmark_icon(mw);
    });

    std::vector<orion::CreateTabBackForwardListEntryQuery> entries;
    entries.reserve(content->custom_uris_back_forward_list.size());
    for (const orion::TabBackForwardListEntryDto& entry : content->custom_uris_back_forward_list)
    {
        orion::CreateTabBackForwardListEntryQuery entry_query{};
        entry_query.tab_id = (entry.tab_id != orion::TabId(0)) ? entry.tab_id : content->id;
        entry_query.uri = entry.uri;
        entry_query.webkit_index = entry.webkit_index;
        entries.push_back(std::move(entry_query));
    }

    global_core_api->replace_tab_back_forward_list_entries(
        content->id,
        std::move(entries),
        [](orion::Error err){
            VERIFY_LOG(err);
        });
}

static gboolean
on_persist_state_debounce_timeout(gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    content->persist_state_timer_id = 0;
    if (content->persist_state_dirty)
    {
        persist_tab_metadata_and_session_state_now(content);
    }
    return G_SOURCE_REMOVE;
}

static void
schedule_persist_tab_metadata_and_session_state(OrionWebviewTabContent* content)
{
    if (!content) return;
    content->persist_state_dirty = TRUE;
    if (content->persist_state_timer_id != 0)
    {
        g_source_remove(content->persist_state_timer_id);
    }
    content->persist_state_timer_id = g_timeout_add_seconds_full(
        G_PRIORITY_LOW,
        3,
        on_persist_state_debounce_timeout,
        content,
        nullptr);
}

static void
snapshot_cb(GBytes* buffer, orion::gtk::WeakRefWrapper content_weak)
{
    auto content_strong = content_weak.lock();
    if (!content_strong) return;
    auto content = ORION_WEBVIEW_TAB_CONTENT(content_strong.get());

    if (!buffer)
    {
        orion::log_verbose("snapshot_cb: no snapshot data received");
        return;
    }

    gsize size = 0;
    gconstpointer data = g_bytes_get_data(buffer, &size);
    if (!data || size == 0)
    {
        return;
    }

    orion::UpdateTabQuery tab_query{};
    tab_query.id = content->id;
    tab_query.update_snapshot_image = true;
    tab_query.snapshot_image.assign(
        static_cast<const uint8_t*>(data),
        static_cast<const uint8_t*>(data) + size);

    global_core_api->update_tab(tab_query, [](orion::Error err){
        VERIFY_LOG(err);
    });
}

static bool
should_skip_tab_snapshot(OrionWebviewTabContent* content)
{
    if (!content || orion_webview_tab_content_get_is_suspended(content))
    {
        return true;
    }
    const std::string uri = orion_webview_tab_content_get_uri(content).uri();
    if (uri.empty() ||
        uri == "about:blank" ||
        uri.starts_with("orion://newtab") ||
        uri.starts_with("orion://new_tab"))
    {
        return true;
    }
    return false;
}

static void
encode_texture_and_persist_snapshot(OrionWebviewTabContent* content, GdkTexture* texture)
{
    if (!content || !texture || should_skip_tab_snapshot(content))
    {
        return;
    }
    const int tex_w = gdk_texture_get_width(texture);
    const int tex_h = gdk_texture_get_height(texture);
    if (tex_w <= 0 || tex_h <= 0)
    {
        return;
    }

    SnapshotEncodeInput* input = nullptr;
    if (GDK_IS_MEMORY_TEXTURE(texture))
    {
        // Offload both pixel download and PNG encoding to the GTask worker thread.
        input = new SnapshotEncodeInput{
            .memory_texture = GDK_TEXTURE(g_object_ref(texture)),
            .pixel_bytes = nullptr,
            .width = tex_w,
            .height = tex_h,
            .stride = 0,
        };
    }
    else
    {
        // GPU-backed texture: download on main thread (GL/Vulkan context safe), then scale & encode on GTask worker.
        GdkTextureDownloader* downloader = gdk_texture_downloader_new(texture);
        gdk_texture_downloader_set_format(downloader, GDK_MEMORY_R8G8B8A8);
        gsize stride = 0;
        GBytes* pixel_bytes = gdk_texture_downloader_download_bytes(downloader, &stride);
        gdk_texture_downloader_free(downloader);
        if (!pixel_bytes || stride == 0)
        {
            if (pixel_bytes) g_bytes_unref(pixel_bytes);
            return;
        }
        input = new SnapshotEncodeInput{
            .memory_texture = nullptr,
            .pixel_bytes = pixel_bytes,
            .width = tex_w,
            .height = tex_h,
            .stride = stride,
        };
    }

    auto* data = new SnapshotData{
        .cb = snapshot_cb,
        .content_weak = orion::gtk::WeakRefWrapper(content),
    };

    GTask* task = g_task_new(nullptr, nullptr, on_snapshot_png_encoded, data);
    g_task_set_task_data(task, input, destroy_snapshot_encode_input);
    g_task_run_in_thread(task, encode_snapshot_png_thread_func);
    g_object_unref(task);
}

static void
orion_webview_tab_content_save_state(OrionWebviewTabContent* content)
{
    orion::log_verbose("async orion_webview_tab_content_save_state: tab_id=%lld", content->id.value);

    // Coalesce rapid LOAD_FINISHED / redirect / title / history updates into a single batched
    // disk write after 3 seconds (flushed immediately on tab switch, suspend, or dispose).
    schedule_persist_tab_metadata_and_session_state(content);
}

static GIcon*
get_default_web_favicon()
{
    static GIcon* default_icon = g_themed_icon_new("ph-globe-simple-symbolic");
    return default_icon;
}

//takes a new ref of icon
static void
orion_webview_tab_content_set_tab_favicon(OrionWebviewTabContent* self, GIcon* icon)
{
    if (!icon && !self->is_on_custom_widget) {
        icon = get_default_web_favicon();
    }
    if(self->icon == icon) return;
    
    if(self->icon)
    {
        g_clear_object(&self->icon);
    }
    if (icon) {
        g_object_ref(icon);
    }
    self->icon = icon;

    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_ICON]);
}
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

static void
orion_webview_tab_content_set_tab_title_internal(OrionWebviewTabContent* self, const char* title)
{
    if(!title) return;
    orion::log_verbose("orion_webview_tab_content_set_tab_title_internal: tab_id=%lld title=%s",
        self->id.value, title
    );

    self->title = title;
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_TAB_TITLE]);
}



static void
orion_webview_tab_reload_on_default_autoplay_setting_change(OrionWebviewTabContent* self, const std::string& website)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);
    global_core_api->get_setting(profile_id, WEBSITE_SETTING(autoplay_default_setting, website),
    [self_weak](orion::GetSettingReply<orion::settings::AutoplayWebsiteSetting> reply) {
        VERIFY_LOG(reply.err);
        if (reply.value != orion::settings::AutoplayWebsiteSetting::not_set) return;
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
        orion_webview_tab_content_reload(self);
    });
}

static void
orion_webview_tab_reload_on_default_user_agent_setting_change(OrionWebviewTabContent* self, const std::string& website)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);
    global_core_api->get_setting(profile_id,
        WEBSITE_SETTING(user_agent, website),
        [self_weak](orion::GetSettingReply<orion::settings::UserAgentWebsiteSetting> reply) {
            VERIFY_LOG(reply.err);
            if (reply.value != orion::settings::UserAgentWebsiteSetting::automatic) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
            orion_webview_tab_content_reload(self);
        });
}

static void
orion_webview_tab_reload_on_custom_user_agent_setting_change(OrionWebviewTabContent* self, const std::string& website)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);
    global_core_api->get_setting_or_default(profile_id,
        WEBSITE_SETTING(user_agent, website),
        orion::settings::websites::user_agent_default_setting_for_all_websites,
        [self_weak](orion::GetSettingReply<orion::settings::UserAgentWebsiteSetting> reply) {
            VERIFY_LOG(reply.err);
            if (reply.value != orion::settings::UserAgentWebsiteSetting::custom) return;
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
            orion_webview_tab_content_reload(self);
        });
}
    


//region Methods to swap between start widget and webview

void
orion_webview_tab_content_flush_pending_persistence(OrionWebviewTabContent* content)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    if (content->persist_state_timer_id != 0)
    {
        g_source_remove(content->persist_state_timer_id);
        content->persist_state_timer_id = 0;
    }
    if (content->persist_state_dirty)
    {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        persist_tab_metadata_and_session_state_now(content);
#else
        content->persist_state_dirty = FALSE;
#endif
    }
}

// this terminates the underlying webkit web process
static void
suspend_webview_internal(OrionWebviewTabContent* content, bool is_idle_auto_suspend)
{
    orion::log_debug("orion_webview_tab_content_suspend_webview (idle=%d)", is_idle_auto_suspend ? 1 : 0);
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(content->content_webview)
    {
        // Preserve the live URI/title before terminating so lazy/suspended queries and wakeups never lose state.
        // Never overwrite Start Page / custom-widget URI with a hidden background webview's old URI.
        if (!content->is_on_custom_widget)
        {
            if (const char* live_uri = webkit_web_view_get_uri(content->content_webview); live_uri && live_uri[0] != '\0')
            {
                content->uri = orion::Uri::parse_strict(live_uri);
                if (content->dto)
                {
                    content->dto->uri = live_uri;
                }
            }
        }
        // Flush metadata + WebKitWebViewSessionState (back/forward history) before terminating the web process.
        persist_tab_metadata_and_session_state_now(content);
        // Skip GPU snapshot readback & PNG encoding during automatic idle background suspend,
        // hidden Start Page webview suspension, or when power-saving is active; suspended tabs
        // still retain their title, favicon, and URL.
        if (!is_idle_auto_suspend && !content->is_on_custom_widget && !cirrus::power::should_save_power())
        {
            if (GtkWidget* container_widget = gtk_widget_get_ancestor(GTK_WIDGET(content), ORION_WEBVIEW_TAB_CONTAINER_TYPE);
                container_widget && ORION_IS_WEBVIEW_TAB_CONTAINER(container_widget))
            {
                if (GdkTexture* thumb = orion_webview_tab_container_get_overview_thumbnail(
                        ORION_WEBVIEW_TAB_CONTAINER(container_widget)))
                {
                    encode_texture_and_persist_snapshot(content, thumb);
                }
            }
        }
        content->web_process_terminated = TRUE;
        content->has_committed_load = FALSE;
        // forcefully terminate the web process immediately
        webkit_web_view_terminate_web_process(content->content_webview);
    }
    else
    {
        orion_webview_tab_content_flush_pending_persistence(content);
    }
    if (content->reader_mode_webview)
    {
        g_clear_pointer(&content->reader_mode_webview, orion::gtk::widget_unparent_wrapper);
        content->reader_mode_is_shown = FALSE;
    }
    content->current_page_resource_domains.clear();
    content->current_page_seen_resource_hosts.clear();
#endif
    if (content->is_loading)
    {
        content->is_loading = FALSE;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_LOADING]);
    }
    if (content->is_playing_audio)
    {
        content->is_playing_audio = FALSE;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_PLAYING_AUDIO]);
        dew_mpris_on_webview_audio_changed(nullptr);
    }
    if (content->is_capturing_camera)
    {
        content->is_capturing_camera = FALSE;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_CAMERA]);
    }
    if (content->is_capturing_microphone)
    {
        content->is_capturing_microphone = FALSE;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_MICROPHONE]);
    }
    if (content->is_capturing_display)
    {
        content->is_capturing_display = FALSE;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_DISPLAY]);
    }
    if (content->is_capturing_media)
    {
        content->is_capturing_media = FALSE;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_MEDIA]);
    }
    orion_webview_tab_content_set_is_suspended(content, true);
    maybe_trim_heap();
}

void
orion_webview_tab_content_suspend_webview(OrionWebviewTabContent* content)
{
    suspend_webview_internal(content, /*is_idle_auto_suspend=*/false);
}

void
orion_webview_tab_content_suspend_webview_idle(OrionWebviewTabContent* content)
{
    suspend_webview_internal(content, /*is_idle_auto_suspend=*/true);
}

void
orion_webview_tab_content_set_is_suspended(OrionWebviewTabContent* content, bool is_suspended)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    const bool prev_effective = (content->is_suspended || content->is_lazy_unloaded);
    content->is_suspended = is_suspended ? TRUE : FALSE;
    const bool next_effective = (content->is_suspended || content->is_lazy_unloaded);
    if (prev_effective != next_effective)
    {
        notify_suspended_state_changed(content);
    }
}

gboolean
orion_webview_tab_content_get_is_suspended(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return (content->is_suspended || content->is_lazy_unloaded) ? TRUE : FALSE;
}

gboolean
orion_webview_tab_content_is_lazy_unloaded(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return content->is_lazy_unloaded;
}

void
orion_webview_tab_content_mark_active(OrionWebviewTabContent* content)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    content->last_active_monotonic_us = boottime_us();
}

gint64
orion_webview_tab_content_get_last_active_monotonic_us(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), 0);
    return content->last_active_monotonic_us;
}

gboolean
orion_webview_tab_content_needs_wake(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (content->webview_request_in_flight) return FALSE;
    if (content->is_on_custom_widget) return FALSE;
    if (content->is_lazy_unloaded || content->is_suspended || content->web_process_terminated) return TRUE;
    if (!content->content_webview) return TRUE;
#endif
    return FALSE;
}

void
orion_webview_tab_content_wake(OrionWebviewTabContent* content)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    content->last_active_monotonic_us = boottime_us();
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (content->is_on_custom_widget)
    {
        // Keep any hidden background WebView behind Start Page suspended until the user
        // navigates forward or loads a URL.
        return;
    }
    const bool was_suspended = (content->is_suspended || content->is_lazy_unloaded);
    const bool was_terminated = (content->web_process_terminated != FALSE);
    content->is_lazy_unloaded = FALSE;
    content->is_suspended = FALSE;
    content->web_process_terminated = FALSE;
    if (was_suspended)
    {
        notify_suspended_state_changed(content);
    }
    if (!content->content_webview)
    {
        if (!content->webview_request_in_flight)
        {
            orion_webview_tab_content_request_webview(content);
        }
        return;
    }
    if (!content->is_on_custom_widget && (was_suspended || was_terminated || !content->has_committed_load))
    {
        g_clear_pointer(&content->current_widget, gtk_widget_unparent);
        gtk_widget_set_visible(GTK_WIDGET(content->content_webview), TRUE);
        orion_webview_tab_content_restore_or_load_current_page(
            content, /*bypass_cache=*/false, was_terminated, /*is_user_reload=*/false);
    }
#endif
}

gboolean
orion_webview_tab_content_get_is_readerable(OrionWebviewTabContent* content)
{
    return content->is_readerable;
}

gboolean
orion_webview_tab_content_get_reader_mode_enabled(OrionWebviewTabContent* content)
{
    return content->reader_mode_enabled;
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static void
clear_outgoing_custom_widget(OrionWebviewTabContent* content)
{
    if (!content) return;
    if (content->outgoing_custom_tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(content), content->outgoing_custom_tick_id);
        content->outgoing_custom_tick_id = 0;
    }
    if (content->outgoing_custom_widget) {
        gtk_widget_remove_css_class(content->outgoing_custom_widget, "orion-start-page-loading");
        g_clear_pointer(&content->outgoing_custom_widget, orion::gtk::widget_unparent_wrapper);
    }
    content->outgoing_custom_opacity = 0.0f;
    content->outgoing_custom_start_us = 0;
}

static gboolean
on_outgoing_custom_fade_tick(GtkWidget* widget, GdkFrameClock* /*frame_clock*/, gpointer /*user_data*/)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(widget);
    if (!content->outgoing_custom_widget) {
        content->outgoing_custom_tick_id = 0;
        content->outgoing_custom_opacity = 0.0f;
        return G_SOURCE_REMOVE;
    }
    constexpr float kFadeDurationUs = 180000.0f;
    const gint64 now = g_get_monotonic_time();
    const float t = std::clamp(static_cast<float>(now - content->outgoing_custom_start_us) / kFadeDurationUs, 0.0f, 1.0f);
    const float eased = 1.0f - (1.0f - t) * (1.0f - t);
    content->outgoing_custom_opacity = 1.0f - eased;
    if (t >= 1.0f) {
        content->outgoing_custom_tick_id = 0;
        gtk_widget_remove_css_class(content->outgoing_custom_widget, "orion-start-page-loading");
        g_clear_pointer(&content->outgoing_custom_widget, orion::gtk::widget_unparent_wrapper);
        content->outgoing_custom_opacity = 0.0f;
        content->outgoing_custom_start_us = 0;
        gtk_widget_queue_draw(widget);
        return G_SOURCE_REMOVE;
    }
    gtk_widget_queue_draw(widget);
    return G_SOURCE_CONTINUE;
}

static void
orion_webview_tab_content_show_webview(OrionWebviewTabContent* content)
{
    orion::log_verbose("orion_webview_tab_content_show_webview: tab_id=%lld", content->id.value);
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    if (!content->content_webview) return;

    // Crossfade the outgoing Start Page / custom widget smoothly over the live WebView
    // instead of hard-cutting on first commit (180ms GPU opacity fade, zero paint delay).
    clear_outgoing_custom_widget(content);
    if (content->is_on_custom_widget && content->current_widget && gtk_widget_get_mapped(GTK_WIDGET(content))) {
        content->outgoing_custom_widget = content->current_widget;
        content->current_widget = NULL;
        gtk_widget_set_can_target(content->outgoing_custom_widget, FALSE);
        gtk_widget_set_focusable(content->outgoing_custom_widget, FALSE);
        content->outgoing_custom_opacity = 1.0f;
        content->outgoing_custom_start_us = g_get_monotonic_time();
        content->outgoing_custom_tick_id = gtk_widget_add_tick_callback(
            GTK_WIDGET(content), on_outgoing_custom_fade_tick, nullptr, nullptr);
    } else {
        g_clear_pointer(&content->current_widget, gtk_widget_unparent);
    }

    if(content->is_on_custom_widget)
    {
        content->is_on_custom_widget = false;
        orion_webview_tab_content_set_tab_favicon(content, G_ICON(webkit_web_view_get_favicon(content->content_webview)));

        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_READERABLE]);
        gtk_widget_queue_resize(GTK_WIDGET(content));
        const char* title = webkit_web_view_get_title(content->content_webview);

        orion_webview_tab_content_set_tab_title_internal(content, title);

        GdkTexture* texture = webkit_web_view_get_favicon(WEBKIT_WEB_VIEW(content->content_webview));
        if(texture)
        {
            orion_webview_tab_content_set_tab_favicon(content, G_ICON(texture));
        }

        content->current_back_forward_index = content->webview_current_back_forward_index;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_BACK]);
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_FORWARD]);
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_BACK_LIST]);
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_FORWARD_LIST]);
        
        orion_webview_tab_content_save_state(content);
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_URI]);
        notify_tls_status(content);

        if(content->webview_is_reader_mode_enabled)
        {
            content->reader_mode_enabled = true;
            g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_READER_MODE_ENABLED]);
        }

        if(content->current_widget)
        {
            //shouldn't really happen but leaving this here for a little code cleanup
            gtk_widget_set_visible(content->current_widget, false);
        }
        gtk_widget_set_visible(GTK_WIDGET(content->content_webview), true);
        if (MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(content))) {
            if (main_window_get_current_tab_content(win) == content) {
                main_window_restore_active_edge_backgrounds(win);
            }
            main_window_sync_trackpad_gestures(win);
        }
    }
}

//requires tab to have an up to date back forward list and corresponding indexes
static void
orion_webview_tab_content_show_widget(OrionWebviewTabContent* content, GtkWidget* widget)
{
    clear_outgoing_custom_widget(content);
    g_clear_pointer(&content->current_widget, gtk_widget_unparent);
    content->current_widget = widget;
    //will inherently cause a rerun of the layout engine
    gtk_widget_set_parent(widget, GTK_WIDGET(content));

    if(content->content_webview)
    {
        if(!content->is_on_custom_widget)
        {
            // Keep the live WebKitWebProcess & BFCache intact so going forward returns
            // instantaneously without force-reloading the page; only pause active media.
            webkit_web_view_evaluate_javascript(
                content->content_webview,
                "document.querySelectorAll('video,audio').forEach(m=>{try{m.pause();}catch(_){}});",
                -1, nullptr, nullptr, nullptr, nullptr, nullptr
            );
            // Start the hidden-webview idle clock from the moment the page moved behind Start Page.
            content->last_active_monotonic_us = boottime_us();
        }
        gtk_widget_set_visible(GTK_WIDGET(content->content_webview), false);
    }
    orion_webview_tab_content_hide_reader_mode_webview(content);
    
    content->is_on_custom_widget = true;
    if (content->content_webview && !orion_webview_tab_content_get_is_suspended(content))
    {
        orion_webview_tab_view_reschedule_idle_sweep();
    }

    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_READERABLE]);
    orion_webview_tab_content_save_state(content);


    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_BACK]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_FORWARD]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_BACK_LIST]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_FORWARD_LIST]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_URI]);
    content->reader_mode_enabled = false;
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_READER_MODE_ENABLED]);
    notify_tls_status(content);

    gtk_widget_set_visible(content->current_widget, true);
    if (MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(content))) {
        if (main_window_get_current_tab_content(win) == content) {
            main_window_restore_active_edge_backgrounds(win);
        }
        main_window_sync_trackpad_gestures(win);
    }
}
#endif

//endregion



//region Navigation methods

gboolean
orion_webview_tab_content_can_go_back(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), false);
    //we can always go back to at least the start widget, unless we are on it
    return content->current_back_forward_index>1;
#else
    return true;
#endif
}

gboolean
orion_webview_tab_content_can_go_forward(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), false);
    return content->current_back_forward_index < (content->back_forward_list_len);
#else
    return true;
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static GList*
get_webkit_fb_glist(OrionWebviewTabContent* content)
{
    if(!content->content_webview) return NULL;

    GList* webkit_fb_list = NULL;
    WebKitBackForwardList* wk_webview_bf_list = webkit_web_view_get_back_forward_list(content->content_webview);

    GList* back_list = webkit_back_forward_list_get_back_list(wk_webview_bf_list); //ordered from highest index to lowest
    
    WebKitBackForwardListItem* current_item = webkit_back_forward_list_get_current_item(wk_webview_bf_list);
    webkit_fb_list = current_item ? g_list_prepend(back_list, current_item) : back_list; //this is the high index end of the list

    GList* forward_list = webkit_back_forward_list_get_forward_list(wk_webview_bf_list); //fun fact, this is ordered newest first
    
    webkit_fb_list = g_list_concat(forward_list, webkit_fb_list); //automatically null checks

    //we mask items that shouldn't be in the bf list, because a custom widget load should've cut them from the list
    guint webkit_fb_list_len = g_list_length(webkit_fb_list);

    //sanity check which should never happen
    if((int64_t)(webkit_fb_list_len + content->custom_uris_back_forward_list.size()) < content->back_forward_list_len)
    {
        orion::log_error("attempted to get webkit fb list in an inconsistent tab state");
        g_list_free(webkit_fb_list);
        return NULL;
    }

    guint n_items_to_cut = webkit_fb_list_len + content->custom_uris_back_forward_list.size() - content->back_forward_list_len;

    if(n_items_to_cut)
    {
        GList* old_head = webkit_fb_list;
        webkit_fb_list = g_list_nth(old_head, n_items_to_cut);
        
        if(webkit_fb_list)
        {
            //this check should be strictly unnecessary, webkit_fb_list should be pointing to a valid element of index >= 1
            //just looks healthier
            if(webkit_fb_list->prev)
            {
                webkit_fb_list->prev->next = NULL;
            }
            webkit_fb_list->prev = NULL;
            
        }

        g_list_free(old_head);
    }

    return webkit_fb_list;
}
#endif

//newest (closest to current index) first
orion::BackForwardList*
orion_webview_tab_content_get_back_list(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    GList* webkit_bf_list = g_list_reverse(get_webkit_fb_glist(content));

    //captures the original state, meaning we are free to modify our local webkit_bf_list variable after this while still ensuring correct freeing
    defer([webkit_bf_list]{ g_list_free(webkit_bf_list); });

    
    //walks from the start of custom uris list (lowest index first) as long as the item's index is less or eq to current index,
    //fills back_list with items from webkit_bf_list that are between last custom uri item and currently checked one
    //inserts this custom uri if it should also be a part of the back list
    //after last strictly smaller is found, inserts the rest from webkit_bf_list
    GList* back_list = NULL;
    int64_t searched_wrapped_index = 0;
    for(auto& item : content->custom_uris_back_forward_list)
    {
        if(item.webkit_index <= content->current_back_forward_index)
        {
            for(int64_t i = searched_wrapped_index + 1; i < item.webkit_index; i++)
            {
                if(webkit_bf_list)
                {
                    auto* webkit_item = static_cast<WebKitBackForwardListItem*>(webkit_bf_list->data);
                    const gchar* title = webkit_back_forward_list_item_get_title(webkit_item);
                    back_list = g_list_prepend(back_list, new orion::BackForwardListEntry{
                        .uri = webkit_back_forward_list_item_get_uri(webkit_item),
                        .title = title?title:""
                    });
                    webkit_bf_list = webkit_bf_list->next;
                }
                else
                {
                    orion::log_debug("orion_webview_tab_content_get_back_list():");
                    orion::log_error("couldn't find enough webkit back forward list entries to fill back_list");
                    break;
                }
            }
            if(item.webkit_index < content->current_back_forward_index)
            {
                back_list = g_list_prepend(back_list, new orion::BackForwardListEntry{
                    .uri = item.uri,
                    .title = orion::custom_uri_get_corresponding_title(item.uri)
                });
            }
            searched_wrapped_index = item.webkit_index;
        }
        else
        {
            break;
        }
    }

    for(int64_t i = searched_wrapped_index + 1; i<content->current_back_forward_index; i++)
    {
        if(webkit_bf_list)
        {
            auto* webkit_item = static_cast<WebKitBackForwardListItem*>(webkit_bf_list->data);
            const gchar* title = webkit_back_forward_list_item_get_title(webkit_item);
            back_list = g_list_prepend(back_list, new orion::BackForwardListEntry{
                .uri = webkit_back_forward_list_item_get_uri(webkit_item),
                .title = title?title:""
            });
            webkit_bf_list = webkit_bf_list->next;
        }
        else
        {
            orion::log_debug("orion_webview_tab_content_get_back_list():");
            orion::log_error("couldn't find enough webkit back forward list entries to fill back_list");
            break;
        }
    }



    return back_list;
#else
    return NULL;
#endif
}

//oldest (closest to current index) first
orion::BackForwardList*
orion_webview_tab_content_get_forward_list(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    //could be made more efficient by adapting the code from get_webkit_bf_glist but working through it in reverse order
    GList* webkit_fb_list = get_webkit_fb_glist(content);

    //captures the original state, meaning we are free to modify our local webkit_fb_list variable after this while still ensuring correct freeing
    defer([webkit_fb_list]{ g_list_free(webkit_fb_list); });

    
    //walks from the end of custom uris list (highest index first) as long as the item's index is higher or eq to current index,
    //fills forward_list with items from webkit_fb_list that are between last custom uri item and currently checked one
    //inserts this custom uri if it should also be a part of the forward list
    //after last strictly smaller is found, inserts the rest from webkit_fb_list
    
    int64_t webkit_fb_list_len = int64_t(g_list_length(webkit_fb_list));
    
    //NOTE: int64_t indexing should be safe, the user would run out of memory way before this becomes an issue,
    //overflow would mean we've consumed on the order of 10s of exabytes of ram

    GList* forward_list = NULL;
    int64_t searched_wrapped_index = content->back_forward_list_len + 1;

    for(auto custom_rit = content->custom_uris_back_forward_list.rbegin(); custom_rit != content->custom_uris_back_forward_list.rend(); ++custom_rit)
    {
        if(custom_rit->webkit_index >= content->current_back_forward_index)
        {
            for(int64_t i = searched_wrapped_index - 1; i > custom_rit->webkit_index; i--)
            {
                if(webkit_fb_list)
                {
                    auto* webkit_item = static_cast<WebKitBackForwardListItem*>(webkit_fb_list->data);
                    const gchar* title = webkit_back_forward_list_item_get_title(webkit_item);
                    forward_list = g_list_prepend(forward_list, new orion::BackForwardListEntry{
                        .uri = webkit_back_forward_list_item_get_uri(webkit_item),
                        .title = title?title:""
                    });
                    webkit_fb_list = webkit_fb_list->next;
                }
                else
                {
                    orion::log_debug("orion_webview_tab_content_get_forward_list():");
                    orion::log_error("couldn't find enough webkit back forward list entries to fill forward_list");
                    break;
                }
            }
            if(custom_rit->webkit_index > content->current_back_forward_index)
            {
                forward_list = g_list_prepend(forward_list, new orion::BackForwardListEntry{
                    .uri = custom_rit->uri,
                    .title = orion::custom_uri_get_corresponding_title(custom_rit->uri)
                });
            }
            if(custom_rit->webkit_index >= searched_wrapped_index)
            {
                orion::log_debug("orion_webview_tab_content_get_forward_list():");
                orion::log_error("custom uris back forward list is misordered/misindexed");
                return forward_list;
            }
            searched_wrapped_index = custom_rit->webkit_index;
        }
        else
        {
            break;
        }
    }

    for(int64_t i = searched_wrapped_index - 1; i > content->current_back_forward_index; i--)
    {
        if(webkit_fb_list)
        {
            auto* webkit_item = static_cast<WebKitBackForwardListItem*>(webkit_fb_list->data);
            const gchar* title = webkit_back_forward_list_item_get_title(webkit_item);
            forward_list = g_list_prepend(forward_list, new orion::BackForwardListEntry{
                .uri = webkit_back_forward_list_item_get_uri(webkit_item),
                .title = title?title:""
            });
            webkit_fb_list = webkit_fb_list->next;
        }
        else
        {
            orion::log_debug("orion_webview_tab_content_get_forward_list():");
            orion::log_error("couldn't find enough webkit back forward list entries to fill forward_list");
            break;
        }
    }



    return forward_list;
#else
    return NULL;
#endif
}

void
orion_webview_tab_content_navigate_to_relative_bf_list_index(OrionWebviewTabContent* content, int64_t relative_index)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (!content->content_webview)
    {
        return;
    }
    WebKitBackForwardList* wk_webview_bf_list = webkit_web_view_get_back_forward_list(content->content_webview);
    int64_t new_index = content->current_back_forward_index + relative_index;
    int64_t max_index = content->back_forward_list_len;
    if(!(1 <= new_index && new_index <= max_index))
    {
        orion::log_debug("orion_webview_tab_content_navigate_to_relative_bf_list_index():");
        orion::log_error("invalid relative back forward list index");
        return;
    }

    auto custom_back_forward_list_it = std::find_if(
        content->custom_uris_back_forward_list.cbegin(),
        content->custom_uris_back_forward_list.cend(),
        [new_index](orion::TabBackForwardListEntryDto a){return a.webkit_index==new_index;});

    if(custom_back_forward_list_it != content->custom_uris_back_forward_list.cend())
    {
        std::string uri = custom_back_forward_list_it->uri;

        std::string title;
        GtkWidget* widget = NULL;
        GIcon* icon = NULL;

        if(orion::custom_uri_get_corresponding_widget(uri, &widget, &title, &icon))
        {
            content->current_back_forward_index = new_index;
            orion_webview_tab_content_show_widget(content, widget);
            orion_webview_tab_content_set_tab_title_internal(content, title.c_str());
            if(icon)
            {
                defer([&icon]{ g_clear_object(&icon); });
                orion_webview_tab_content_set_tab_favicon(content, icon);
            }
        }
        else
        {
            orion::log_debug("orion_webview_tab_content_navigate_to_relative_bf_list_index():");
            orion::log_error("failed to parse %s from back forward list as a custom uri", uri.c_str());
            //non working custom uris should never appear in the custom back forward list, this ends up being a noop
            return;
        }
    }
    else
    {
        if(content->webview_current_back_forward_index == new_index)
        {
            if(content->last_webview_page_was_readered) orion_webview_tab_content_show_reader_mode_webview(content);
            if(content->is_suspended || content->web_process_terminated || !content->has_committed_load)
            {
                const bool was_terminated = content->web_process_terminated;
                content->web_process_terminated = FALSE;
                orion_webview_tab_content_set_is_suspended(content, false);
                orion_webview_tab_content_restore_or_load_current_page(
                    content, /*bypass_cache=*/false, was_terminated, /*is_user_reload=*/false);
            }
            orion_webview_tab_content_show_webview(content);
        }
        else
        {
            GList* webkit_bf_list = g_list_reverse(get_webkit_fb_glist(content));
            defer([webkit_bf_list]{ g_list_free(webkit_bf_list); });
            
            //this index also starts from 1 for the first item in the GList
            int64_t webkit_bf_list_index = new_index - std::count_if(
                content->custom_uris_back_forward_list.cbegin(),
                content->custom_uris_back_forward_list.cend(),
                [new_index](orion::TabBackForwardListEntryDto a){ return a.webkit_index<new_index; }); //should never equal based on our prior search
            
            WebKitBackForwardListItem* item = WEBKIT_BACK_FORWARD_LIST_ITEM(g_list_nth_data(webkit_bf_list, webkit_bf_list_index - 1));
            if(!item)
            {
                orion::log_debug("orion_webview_tab_content_navigate_to_relative_bf_list_index():");
                orion::log_error("failed to find new index in webkits back forward list");
                return;
            }
            else
            {
                if(content->is_on_custom_widget)
                {
                    content->next_load_finished_should_show_webview = true;
                    if(content->is_suspended)
                    {
                        orion_webview_tab_content_set_is_suspended(content, false);
                    }
                    content->web_process_terminated = FALSE;
                }
                //orion_webkit_webview_ignore_next_download(ORION_WEBKIT_WEBVIEW(content->content_webview));
                webkit_web_view_go_to_back_forward_list_item(content->content_webview, item);
            }
        }
    }
#endif
}

void
orion_webview_tab_content_go_back(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(orion_webview_tab_content_can_go_back(content))
    {
        orion_webview_tab_content_navigate_to_relative_bf_list_index(content, -1);
    }
    else
    {
        orion::log_error("Webview tab page go back called but can't go back for page 0x%lx", content);
    }
#endif
}

void
orion_webview_tab_content_go_forward(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    if(orion_webview_tab_content_can_go_forward(content))
    {
        orion_webview_tab_content_navigate_to_relative_bf_list_index(content, 1);
    }
    else
    {
        orion::log_error("Webview tab page go forward called but can't go forward for page 0x%lx", content);
    }
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static std::string
orion_webview_tab_content_get_fallback_web_uri(OrionWebviewTabContent* content)
{
    if (content->content_webview)
    {
        if (WebKitBackForwardList* list = webkit_web_view_get_back_forward_list(content->content_webview))
        {
            if (WebKitBackForwardListItem* item = webkit_back_forward_list_get_current_item(list))
            {
                const char* item_uri = webkit_back_forward_list_item_get_uri(item);
                if (item_uri && item_uri[0] != '\0')
                {
                    return item_uri;
                }
            }
        }
        const char* wv_uri = webkit_web_view_get_uri(content->content_webview);
        if (wv_uri && wv_uri[0] != '\0')
        {
            return wv_uri;
        }
    }
    if (content->dto && !content->dto->uri.empty())
    {
        return content->dto->uri;
    }
    if (content->uri && !content->uri->uri().empty())
    {
        return content->uri->uri();
    }
    return "";
}

static void
orion_webview_tab_content_restore_or_load_current_page(
    OrionWebviewTabContent* content, bool bypass_cache, bool was_terminated, bool is_user_reload)
{
    WebKitWebView* webview = content->content_webview;
    if (!webview)
    {
        content->pending_reload = TRUE;
        if (bypass_cache)
        {
            content->pending_reload_bypass_cache = TRUE;
        }
        return;
    }

    // If this tab is currently showing a crash recovery page, reload the preserved original URI directly
    if (ORION_IS_WEBKIT_WEBVIEW(webview))
    {
        if (const char* crashed_uri = orion_webkit_webview_get_crashed_uri(ORION_WEBKIT_WEBVIEW(webview)))
        {
            std::string target_uri(crashed_uri);
            orion_webkit_webview_clear_crashed_uri(ORION_WEBKIT_WEBVIEW(webview));
            if (webkit_web_view_is_loading(webview))
            {
                webkit_web_view_stop_loading(webview);
            }
            if (!target_uri.empty() && target_uri != "about:blank")
            {
                webkit_web_view_load_uri(webview, target_uri.c_str());
                return;
            }
        }
    }

    WebKitBackForwardList* list = webkit_web_view_get_back_forward_list(webview);
    WebKitBackForwardListItem* current_item = list ? webkit_back_forward_list_get_current_item(list) : nullptr;
    const char* item_uri = current_item ? webkit_back_forward_list_item_get_uri(current_item) : nullptr;
    const char* wv_uri = webkit_web_view_get_uri(webview);
    const std::string fallback_uri = orion_webview_tab_content_get_fallback_web_uri(content);

    const bool has_live_committed_page =
        content->has_committed_load &&
        !was_terminated &&
        wv_uri && wv_uri[0] != '\0' &&
        current_item != nullptr;

    if (has_live_committed_page)
    {
        if (bypass_cache)
        {
            webkit_web_view_reload_bypass_cache(webview);
        }
        else
        {
            webkit_web_view_reload(webview);
        }

        if (!webkit_web_view_is_loading(webview) && !fallback_uri.empty())
        {
            orion::log_debug(
                "orion_webview_tab_content_restore_or_load_current_page: reload did not start loading, falling back to load_uri(%s)",
                fallback_uri.c_str());
            webkit_web_view_load_uri(webview, fallback_uri.c_str());
        }
        return;
    }

    // For uncommitted restored tabs, terminated web processes, or missing URI/BFL items, calling
    // webkit_web_view_reload() can wedge WebKit (is-loading=TRUE with no navigation). Stop any
    // wedged provisional load first, then use go_to_back_forward_list_item() for initial restore
    // (preserving back/forward history) or load_uri() as a direct fallback.
    if (webkit_web_view_is_loading(webview))
    {
        webkit_web_view_stop_loading(webview);
    }

    const bool can_use_bf_restore =
        !bypass_cache &&
        current_item != nullptr &&
        item_uri && item_uri[0] != '\0' &&
        !(is_user_reload && content->attempted_bf_restore);

    if (can_use_bf_restore)
    {
        content->attempted_bf_restore = TRUE;
        webkit_web_view_go_to_back_forward_list_item(webview, current_item);
        if (!webkit_web_view_is_loading(webview) && !fallback_uri.empty())
        {
            orion::log_debug(
                "orion_webview_tab_content_restore_or_load_current_page: go_to_back_forward_list_item did not start loading, falling back to load_uri(%s)",
                fallback_uri.c_str());
            webkit_web_view_load_uri(webview, fallback_uri.c_str());
        }
    }
    else if (!fallback_uri.empty())
    {
        webkit_web_view_load_uri(webview, fallback_uri.c_str());
    }
    else
    {
        if (bypass_cache)
        {
            webkit_web_view_reload_bypass_cache(webview);
        }
        else
        {
            webkit_web_view_reload(webview);
        }
    }
}
#endif

static void
orion_webview_tab_content_reload_internal(OrionWebviewTabContent* content, bool bypass_cache)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content));
    if(content->is_on_custom_widget)
    {
        auto it = std::find_if(
            content->custom_uris_back_forward_list.cbegin(),
            content->custom_uris_back_forward_list.cend(),
            [index = content->current_back_forward_index](orion::TabBackForwardListEntryDto a){return a.webkit_index == index;});

        if(it == content->custom_uris_back_forward_list.cend())
        {
            orion::log_debug("error: tab content is_on_custom_widget set but coresponding uri not found in its custom_uris_back_forward_list");
            return;
        }

        //TODO: possibly reload page title, icon as well
        std::string uri = it->uri;

        std::string title;
        GtkWidget* widget = NULL;
        GIcon* icon = NULL;

        if(orion::custom_uri_get_corresponding_widget(uri, &widget, &title, &icon))
        {
            orion_webview_tab_content_show_widget(content, widget);
            orion_webview_tab_content_set_tab_title_internal(content, title.c_str());
            if(icon)
            {
                defer([&icon]{ g_clear_object(&icon); });
                orion_webview_tab_content_set_tab_favicon(content, icon);
            }
        }
        else
        {
            orion::log_error("failed to parse %s from back forward list as a custom uri", uri.c_str());
            //non working custom uris should never appear in the custom back forward list
            return;
        }
        return;
    }

    const bool was_terminated = content->web_process_terminated;
    const bool was_effective_suspended = (content->is_suspended || content->is_lazy_unloaded);
    content->web_process_terminated = FALSE;
    content->is_lazy_unloaded = FALSE;
    content->is_suspended = FALSE;
    if (was_effective_suspended)
    {
        notify_suspended_state_changed(content);
    }

    if (!content->content_webview)
    {
        if (bypass_cache || !content->dto)
        {
            content->pending_reload = TRUE;
            if (bypass_cache)
            {
                content->pending_reload_bypass_cache = TRUE;
            }
        }
        if (!content->webview_request_in_flight)
        {
            orion_webview_tab_content_request_webview(content);
        }
        return;
    }

    g_clear_pointer(&content->current_widget, gtk_widget_unparent);
    gtk_widget_set_visible(GTK_WIDGET(content->content_webview), TRUE);

    orion_webview_tab_content_restore_or_load_current_page(
        content, bypass_cache, was_terminated, /*is_user_reload=*/true);
#else
    (void)content;
    (void)bypass_cache;
#endif
}

void
orion_webview_tab_content_reload(OrionWebviewTabContent* content)
{
    orion_webview_tab_content_reload_internal(content, /*bypass_cache=*/false);
}

void
orion_webview_tab_content_close(OrionWebviewTabContent* content, std::function<void(orion::Error)> done_cb)
{
    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    g_assert(main_window);
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);
    orion::WindowId window_id = main_window_get_window_id(main_window);
    orion::gtk::main_window::close_tab_tracking_recent(content->id, profile_id, window_id, std::move(done_cb));
}

static int64_t
page_zoom_to_zoom_percent(orion::settings::PageZoom zoom)
{
    switch (zoom) {
        case orion::settings::PageZoom::zoom_50:
            return 50;
        case orion::settings::PageZoom::zoom_75:
            return 75;
        case orion::settings::PageZoom::zoom_80:
            return 80;
        case orion::settings::PageZoom::zoom_85:
            return 85;
        case orion::settings::PageZoom::zoom_90:
            return 90;
        case orion::settings::PageZoom::zoom_95:
            return 95;
        case orion::settings::PageZoom::zoom_100:
            return 100;
        case orion::settings::PageZoom::zoom_115:
            return 115;
        case orion::settings::PageZoom::zoom_125:
            return 125;
        case orion::settings::PageZoom::zoom_150:
            return 150;
        case orion::settings::PageZoom::zoom_175:
            return 175;
        case orion::settings::PageZoom::zoom_200:
            return 200;
        case orion::settings::PageZoom::zoom_250:
            return 250;
        case orion::settings::PageZoom::zoom_300:
            return 300;
        default:
            orion::log_warning("page_zoom_to_zoom_percent: unknown PageZoom %d, defaulting to %d, zoom percent %d",
                static_cast<int>(zoom), static_cast<int>(orion::settings::PageZoom::zoom_100), 100
            );
            return 100;
    }
}

void
orion_webview_tab_content_change_zoom(OrionWebviewTabContent* self, int64_t delta, bool reset)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::Uri current_uri = orion_webview_tab_content_get_uri(self);
    std::string website = current_uri.authority();
    orion::gtk::WeakRefWrapper self_weak(self);

    if (reset) {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT && WEBKIT_CHECK_VERSION(2, 54, 0)
        if (self->content_webview) {
            webkit_web_view_set_magnification(self->content_webview, 1.0);
        }
        if (self->reader_mode_webview) {
            webkit_web_view_set_magnification(self->reader_mode_webview, 1.0);
        }
#endif
        auto setting = WEBSITE_SETTING(page_zoom, website);
        orion::SetSettingQuery query{
            .profile_id = profile_id,
            .key = setting.key(),
            .realm = setting.realm(),
            .key_name = setting.key_name(),
            .type = setting.type(),
            .value = setting.default_value_as_string(),
            .default_value = setting.default_value_as_string(),
        };

        global_core_api->set_setting_raw(query,
        [self_weak,website](orion::SetSettingReply<std::string> reply){
            VERIFY_LOG(reply.err);
            if (reply.err) return;

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());

            orion::log_verbose("orion_webview_tab_content_change_zoom: reset website=%s", website.c_str());
            orion_webview_tab_content_sync_webview_zoom_level(self);
            if (MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self))) {
                if (orion_webview_tab_content_get_id(self) == main_window_get_current_tab_id(win)) {
                    main_window_show_zoom_hud(win, 100);
                }
            }
        });
        return;
    }

    global_core_api->get_setting_or_default(
        profile_id,
        WEBSITE_SETTING(page_zoom, website),
        orion::settings::websites::page_zoom_default_setting_for_all_websites,
        [self_weak,profile_id,website,delta](orion::GetSettingReply<orion::settings::PageZoom> reply){
        VERIFY_LOG(reply.err);
        
        orion::settings::PageZoom zoom = reply.value;
        int64_t val = static_cast<int64_t>(zoom) + delta;
        if (val < static_cast<int64_t>(orion::settings::PageZoom::zoom_50)) {
            val = static_cast<int64_t>(orion::settings::PageZoom::zoom_50);
        }
        if (val > static_cast<int64_t>(orion::settings::PageZoom::zoom_300)) {
            val = static_cast<int64_t>(orion::settings::PageZoom::zoom_300);
        }
        zoom = static_cast<orion::settings::PageZoom>(val);

        global_core_api->set_setting(profile_id, WEBSITE_SETTING(page_zoom, website), zoom,
        [self_weak,zoom,website](orion::SetSettingReply<orion::settings::PageZoom> reply){
            VERIFY_LOG(reply.err);

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());

            orion::log_verbose("orion_webview_tab_content_change_zoom: website=%s zoom_percent=%d",
                website.c_str(), page_zoom_to_zoom_percent(zoom)
            );
            orion_webview_tab_content_set_zoom(self, zoom);
            if (MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self))) {
                if (orion_webview_tab_content_get_id(self) == main_window_get_current_tab_id(win)) {
                    int64_t effective_pct = page_zoom_to_zoom_percent(zoom);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT && WEBKIT_CHECK_VERSION(2, 54, 0)
                    if (WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(self)) {
                        effective_pct = std::llround(effective_pct * webkit_web_view_get_magnification(wv));
                    }
#endif
                    main_window_show_zoom_hud(win, effective_pct);
                }
            }
        });
    });
}

void
orion_webview_tab_content_zoom_in(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_change_zoom(self, 1, false);
}

void
orion_webview_tab_content_zoom_out(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_change_zoom(self, -1, false);
}

void
orion_webview_tab_content_reset_zoom(OrionWebviewTabContent* self)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT && WEBKIT_CHECK_VERSION(2, 54, 0)
    if (self && !self->is_on_custom_widget) {
        if (WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(self)) {
            if (webkit_web_view_get_magnification(wv) != 1.0) {
                webkit_web_view_set_magnification(wv, 1.0);
            }
        }
    }
#endif
    orion_webview_tab_content_change_zoom(self, 0, true);
}

void
orion_webview_tab_content_sync_webview_zoom_level(OrionWebviewTabContent* self)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (!self->content_webview) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    // Note that orion_webview_tab_content_get_uri may still return stale data here
    orion::Uri current_uri = orion::Uri::parse_user_input(webkit_web_view_get_uri(self->content_webview));
    std::string website = current_uri.authority();
    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_setting_or_default(
        profile_id,
        WEBSITE_SETTING(page_zoom, website),
        orion::settings::websites::page_zoom_default_setting_for_all_websites,
        [self_weak,website](orion::GetSettingReply<orion::settings::PageZoom> reply){
        VERIFY_LOG(reply.err);
        orion::settings::PageZoom zoom = reply.value;

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());

        int64_t zoom_percent = page_zoom_to_zoom_percent(zoom);
        orion::log_verbose("orion_webview_tab_content_sync_webview_zoom_level: website=%s zoom_percent=%d",
            website.c_str(), zoom_percent
        );
        orion_webview_tab_content_set_zoom(self, zoom);
    });
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}
void
orion_webview_tab_content_evaluate_javascript(OrionWebviewTabContent* self, const char* script, gssize length,
    const char* world_name, const char* source_uri, GCancellable* cancellable, GAsyncReadyCallback callback, gpointer data)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(!self->is_on_custom_widget && self->content_webview)
    {
        webkit_web_view_evaluate_javascript(self->content_webview, script, length, world_name, source_uri, cancellable, callback, data);
    }
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
struct GetSelectedTextData {
    std::function<void(std::string)> done_cb;
};

static void
on_get_selected_text_finish(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    auto data = static_cast<GetSelectedTextData*>(user_data);
    defer([data]{ delete data; });

    WebKitWebView* webview = WEBKIT_WEB_VIEW(source_object);

    GError* error = NULL;
    JSCValue* value = webkit_web_view_evaluate_javascript_finish(webview, res, &error);
    if (error) {
        defer([error]{ g_error_free(error); });
        orion::log_error("on_get_selected_text_finish: failed to run javascript: %s", error->message);
        data->done_cb("");
        return;
    }

    if (!jsc_value_is_string(value)) {
        data->done_cb("");
        return;
    }

    char* text = jsc_value_to_string(value);
    defer([text]{ g_free(text); });

    data->done_cb(std::string(text));
}
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

void
orion_webview_tab_content_get_selected_text(OrionWebviewTabContent* content, std::function<void(std::string)> done_cb)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    if (self->is_on_custom_widget || !self->content_webview) {
        done_cb("");
        return;
    }

    GetSelectedTextData* data = new GetSelectedTextData{ .done_cb = done_cb };
    std::string script = orion::gtk::get_selected_text_script();

    webkit_web_view_evaluate_javascript(
        self->content_webview, script.c_str(), -1, NULL, NULL, NULL,
        on_get_selected_text_finish, data
    );
#else
    done_cb("");
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

void
orion_webview_tab_content_scroll_to_selection(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    if (!self->is_on_custom_widget && self->content_webview) {
        std::string script = orion::gtk::get_scroll_to_selection_script();
        webkit_web_view_evaluate_javascript(self->content_webview, script.c_str(), -1, NULL, NULL, NULL, NULL, NULL);
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_sync_website_setting_bool(
    OrionWebviewTabContent* self,
    std::string setting_name,
    std::function<void(OrionWebviewTabContent*, bool)> apply_setting_func)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (!self->content_webview) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!win) return;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    // Note that orion_webview_tab_content_get_uri may still return stale data here
    orion::Uri current_uri = orion::Uri::parse_user_input(webkit_web_view_get_uri(self->content_webview));
    std::string website = current_uri.authority();
    orion::gtk::WeakRefWrapper self_weak(self);

    orion::GetSettingForWebsiteOrDefaultQuery query{
        .profile_id = profile_id,
        .website = website,
        .key_name = setting_name,
    };

    global_core_api->get_setting_for_website_or_default(query,
    [self_weak,website,apply=std::move(apply_setting_func),setting_name]
    (orion::GetSettingForWebsiteOrDefaultReply reply){
        VERIFY_LOG(reply.err);
        bool enabled{};
        VERIFY_LOG(orion::settings::unmarshal_value(reply.value, &enabled));

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());

        orion::log_verbose(
            "orion_webview_tab_content_sync_website_setting_bool: setting=%s website=%s enabled=%d",
            setting_name.c_str(), website.c_str(), enabled
        );
        apply(self, enabled);
    });
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_sync_content_blockers(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_sync_website_setting_bool(
        self,
        orion::settings::website::specific::enable_content_blockers.key_name(),
        [](OrionWebviewTabContent* self, bool enable){ orion_webview_tab_content_set_enable_content_blockers(self, enable); }
    );
}

static void
orion_webview_tab_content_sync_intelligent_tracking_prevention(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_sync_website_setting_bool(
        self,
        orion::settings::website::specific::enable_intelligent_tracking_prevention.key_name(),
        orion_webview_tab_content_set_enable_intelligent_tracking_prevention
    );
}

// Not used in the current implementation
static void
orion_webview_tab_content_sync_block_web_fonts(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_sync_website_setting_bool(
        self,
        orion::settings::website::specific::block_web_fonts.key_name(),
        orion_webview_tab_content_set_block_web_fonts
    );
}

static void
orion_webview_tab_content_sync_enable_javascript(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_sync_website_setting_bool(
        self,
        orion::settings::website::specific::enable_javascript.key_name(),
        orion_webview_tab_content_set_enable_javascript
    );
}

static void
orion_webview_tab_content_sync_enable_cookies(OrionWebviewTabContent* self)
{
    orion_webview_tab_content_sync_website_setting_bool(
        self,
        orion::settings::website::specific::enable_cookies.key_name(),
        orion_webview_tab_content_set_enable_cookies
    );
}

//endregion



//region WebView callbacks

//all callbacks can be ignored if webkit doesn't exist
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

static void
orion_webview_tab_content_on_uri_initialized_or_changed(OrionWebviewTabContent* self)
{
    if (!self->content_webview) return;
    // Note that orion_webview_tab_content_get_uri may still return stale data here
    orion::Uri uri = orion::Uri::parse_user_input(webkit_web_view_get_uri(self->content_webview));
    orion::log_verbose("orion_webview_tab_content_on_uri_initialized_or_changed: uri=%s", uri.uri().c_str());
    orion_webview_tab_content_sync_webview_zoom_level(self);

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !GTK_IS_WINDOW(root)) {
        orion::log_warning("orion_webview_tab_content_on_uri_initialized_or_changed: root is not a window");
        return;
    }
    MainWindow* win = MAIN_WINDOW(root);
    orion::TabId current_tab_id = main_window_get_current_tab_id(win);
    if (self->id == current_tab_id) {
        main_window_on_current_website_change(win);
    }
}

void
orion_webview_tab_content_show_web_inspector(OrionWebviewTabContent* content)
{
    if (!content->content_webview) return;
    orion::log_debug("orion_webview_tab_content_show_web_inspector");
    //Redundantly set enable, but just to be sure.
    WebKitSettings* settings = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(content->content_webview));
    g_object_set(G_OBJECT(settings), "enable-developer-extras", TRUE, NULL);
    WebKitWebInspector* inspector = webkit_web_view_get_inspector(WEBKIT_WEB_VIEW(content->content_webview));
    webkit_web_inspector_show(WEBKIT_WEB_INSPECTOR(inspector));
}

void
orion_webview_tab_content_toggle_web_inspector(OrionWebviewTabContent* content)
{
    if (!content->content_webview) return;
    orion::log_verbose(
        "orion_webview_tab_content_toggle_web_inspector: is_visible=%d",
        content->web_inspector_is_visible);

    WebKitSettings* settings = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(content->content_webview));
    g_object_set(G_OBJECT(settings), "enable-developer-extras", TRUE, NULL); // just to be sure

    WebKitWebInspector* inspector = webkit_web_view_get_inspector(WEBKIT_WEB_VIEW(content->content_webview));

    if (content->web_inspector_is_visible) {
        webkit_web_inspector_close(WEBKIT_WEB_INSPECTOR(inspector));
    } else {
        webkit_web_inspector_show(WEBKIT_WEB_INSPECTOR(inspector));
    }
}

//triggers on uri changed callback from webview
static void
on_webview_uri_changed(WebKitWebView* self, GParamSpec* pspec, OrionWebviewTabContent* content)
{
    orion::log_verbose("on_webview_uri_changed: new_uri=%s", webkit_web_view_get_uri(self));
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_URI]);
}

//triggers on title changed callback from webview
static void
on_webview_title_changed(WebKitWebView* self, GParamSpec* pspec, OrionWebviewTabContent* content)
{
    if (content->is_on_custom_widget) {
        return;
    }

    orion::TabId tab_id = content->id;
    orion::gtk::WeakRefWrapper self_weak(self);
    orion::gtk::WeakRefWrapper content_weak(content);

    if(!content->is_suspended) 
    {
        const gchar* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(self));

        orion_webview_tab_content_set_tab_title_internal(content, title);
        
        orion::UpdateTabQuery tab_query{
            .id = content->id,
            .name = title ? title : "",
            .update_name = true,
        };
        global_core_api->update_tab(tab_query, [](orion::Error err){
            VERIFY_LOG(err);
        });
    }
}

static void
on_webview_favicon_changed(WebKitWebView* self, GParamSpec* pspec, OrionWebviewTabContent* content)
{
    if(!content->is_on_custom_widget)
    {
        GIcon* icon = G_ICON(webkit_web_view_get_favicon(self));
        orion_webview_tab_content_set_tab_favicon(content, icon);
    }
}

static void
on_webview_is_loading_changed(WebKitWebView* self, GParamSpec* pspec, OrionWebviewTabContent* content)
{
    content->is_loading = webkit_web_view_is_loading(self);
    if (!content->is_loading && content->is_on_custom_widget && content->current_widget) {
        gtk_widget_remove_css_class(content->current_widget, "orion-start-page-loading");
    }
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_LOADING]);
}

static void
on_webview_is_playing_audio_changed(WebKitWebView* self, GParamSpec* pspec, OrionWebviewTabContent* content)
{
    content->is_playing_audio = webkit_web_view_is_playing_audio(self);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_PLAYING_AUDIO]);
    dew_mpris_on_webview_audio_changed(G_OBJECT(self));
}

static void
on_webview_is_muted_changed(WebKitWebView* self, GParamSpec* pspec, OrionWebviewTabContent* content)
{
    content->is_muted = webkit_web_view_get_is_muted(self);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_MUTED]);
}

static void
on_webview_media_capture_changed(WebKitWebView* self, GParamSpec* /*pspec*/, OrionWebviewTabContent* content)
{
    if (!ORION_IS_WEBKIT_WEBVIEW(self)) return;
    OrionWebkitWebview* orion_wv = ORION_WEBKIT_WEBVIEW(self);
    gboolean cam = orion_webkit_webview_get_is_capturing_camera(orion_wv);
    gboolean mic = orion_webkit_webview_get_is_capturing_microphone(orion_wv);
    gboolean disp = orion_webkit_webview_get_is_capturing_display(orion_wv);
    gboolean any = orion_webkit_webview_get_is_capturing_media(orion_wv);

    if (content->is_capturing_camera != cam) {
        content->is_capturing_camera = cam;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_CAMERA]);
    }
    if (content->is_capturing_microphone != mic) {
        content->is_capturing_microphone = mic;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_MICROPHONE]);
    }
    if (content->is_capturing_display != disp) {
        content->is_capturing_display = disp;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_DISPLAY]);
    }
    if (content->is_capturing_media != any) {
        content->is_capturing_media = any;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_CAPTURING_MEDIA]);
    }
}

gboolean
orion_webview_tab_content_get_is_capturing_camera(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return content->is_capturing_camera;
}

gboolean
orion_webview_tab_content_get_is_capturing_microphone(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return content->is_capturing_microphone;
}

gboolean
orion_webview_tab_content_get_is_capturing_display(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return content->is_capturing_display;
}

gboolean
orion_webview_tab_content_get_is_capturing_media(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return content->is_capturing_media;
}

static void
on_find_controller_found_text(WebKitFindController* find_controller, guint match_count, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    WebKitWebView* displayed = orion_webview_tab_content_get_displayed_webview(content);
    if (!displayed || webkit_web_view_get_find_controller(displayed) != find_controller) {
        return;
    }
    if (content->find_suppress_next_result_callback) {
        content->find_suppress_next_result_callback = FALSE;
        return;
    }
    if (content->find_result_callback) content->find_result_callback(match_count, TRUE);
}

static void
on_find_controller_failed_to_find_text(WebKitFindController* find_controller, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    WebKitWebView* displayed = orion_webview_tab_content_get_displayed_webview(content);
    if (!displayed || webkit_web_view_get_find_controller(displayed) != find_controller) {
        return;
    }
    if (content->find_suppress_next_result_callback) {
        content->find_suppress_next_result_callback = FALSE;
        return;
    }
    if (content->find_result_callback) content->find_result_callback(0, FALSE);
}

std::string
js_quote_jsc(const char* text)
{
    JSCContext* ctx = jsc_context_new();
    defer([ctx]{ g_object_unref(ctx); });

    JSCValue* v = jsc_value_new_string(ctx, text);
    defer([v]{ g_object_unref(v); });

    char* escaped = jsc_value_to_json(v, 0);
    defer([escaped]{ g_free(escaped); });

    return std::string(escaped);
}

static void
on_input_focus_message(
    WebKitUserContentManager* mgr,
    JSCValue* message,
    gpointer user_data
);

static void
fill_username_password_finish(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    WebKitWebView* webview = WEBKIT_WEB_VIEW(source_object);

    GError* error = NULL;
    JSCValue* value = webkit_web_view_evaluate_javascript_finish(webview, res, &error);
    if (error) {
        defer([error]{ g_error_free(error); });
        orion::log_error("fill_username_password_finish: failed to run javascript: %s", error->message);
        return;
    }

    if (jsc_value_is_string(value)) {
        orion::log_debug("fill_username_password_finish: javascript returned a string");
    } else if (jsc_value_is_undefined(value)) {
        orion::log_debug("fill_username_password_finish: javascript result is undefined");
    } else if (jsc_value_is_number(value)) {
        orion::log_debug("fill_username_password_finish: javascript result is number");
    } else if (jsc_value_is_boolean(value)) {
        orion::log_debug("fill_username_password_finish: javascript result is boolean");
    } else if (jsc_value_is_null(value)) {
        orion::log_debug("fill_username_password_finish: javascript result is null");
    } else if (jsc_value_is_array(value)) {
        orion::log_debug("fill_username_password_finish: javascript result is array");
    } else if (jsc_value_is_object(value)) {
        orion::log_debug("fill_username_password_finish: javascript result is object");
    } else {
        orion::log_debug("fill_username_password_finish: javascript return result of unknown type");
    }
}

struct AutofillQuery
{
    WebKitWebView* webview;
    std::string username;
    std::string password;
    bool auto_submit;
    bool skip_username; // if true, then it will not fill the username field
};

static void
fill_username_password(const AutofillQuery& data)
{
    // Build JS that dispatches the CustomEvent consumed by the user script
    gchar* js = g_strdup_printf(R"(
        window.dispatchEvent(new CustomEvent('Autofill:fill', {
            detail: {
                username: %s,
                password: %s,
                autoSubmit: %s,
                skipUsername: %s
            }
        }));
    )", // escape username and password fields properly (they come from untrusted source),
        // g_shell_quote is insufficient
        js_quote_jsc(data.username.c_str()).c_str(),
        js_quote_jsc(data.password.c_str()).c_str(),
        (data.auto_submit ? "true" : "false"),
        (data.skip_username ? "true" : "false")
    );
    defer([js]{ g_free(js); });

    webkit_web_view_evaluate_javascript(
        data.webview, js,
        -1, // NUL-terminated string
        AUTOFILL_WORLD, // world_name: dispatch inside isolated autofill world
        NULL, // source_uri
        NULL, // cancellable
        fill_username_password_finish, // callback
        NULL  // user_data
    );
}

static gboolean
unparent_widget_later(gpointer user_data)
{
    GtkWidget* widget = GTK_WIDGET(user_data);
    GtkWidget* parent = gtk_widget_get_parent(widget);
    if (parent) {
        gtk_widget_unparent(widget);
    }
    return G_SOURCE_REMOVE;
}

static void
dismiss_autofill_popover(OrionWebviewTabContent* tab_content, bool immediate_unparent = false)
{
    if (!tab_content) {
        return;
    }
    tab_content->autofill_request_gen++;
    GtkPopover* popover = tab_content->autofill_popover;
    tab_content->autofill_popover = nullptr;
    tab_content->is_autofill_popover_showing = false;
    if (!popover) {
        return;
    }
    gtk_popover_popdown(popover);
    if (immediate_unparent) {
        if (gtk_widget_get_parent(GTK_WIDGET(popover))) {
            gtk_widget_unparent(GTK_WIDGET(popover));
        }
    } else {
        g_idle_add_full(
            G_PRIORITY_LOW,
            unparent_widget_later,
            g_object_ref(popover),
            g_object_unref
        );
    }
}

static void
on_autofill_popover_closed(GtkPopover* popover, gpointer user_data)
{
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    if (tab_content && tab_content->autofill_popover == popover) {
        tab_content->autofill_popover = nullptr;
        tab_content->is_autofill_popover_showing = false;
    }

    // Unparent on idle so button click callbacks complete cleanly before teardown.
    g_idle_add_full(
        G_PRIORITY_LOW,
        unparent_widget_later,
        g_object_ref(popover),
        g_object_unref
    );
}

struct AutofillCbData {
    orion::TabId tab_id;
    MainWindow* win;
    orion::PasswordItemId item_id{}; // optional, used only in on_fill_username_password_from_popover_menu
    std::string expected_origin{};   // optional, used for post-dialog origin re-verification
};

static std::string
normalize_host_for_autofill(std::string host)
{
    for (char& ch : host) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (!host.empty() && host.front() == '[') {
        const auto close = host.find(']');
        if (close != std::string::npos) {
            host.resize(close + 1);
        }
    } else {
        const auto colon = host.find(':');
        if (colon != std::string::npos && host.rfind(':') == colon) {
            host.resize(colon);
        }
    }
    while (!host.empty() && host.back() == '.') {
        host.pop_back();
    }
    return host;
}

static std::string
webview_canonical_origin(WebKitWebView* webview)
{
    if (!webview) {
        return "";
    }
    const char* uri_cstr = webkit_web_view_get_uri(webview);
    if (!uri_cstr || uri_cstr[0] == '\0') {
        return "";
    }
    orion::Uri parsed = orion::Uri::parse_strict(uri_cstr);
    if (parsed.scheme().empty() || parsed.authority().empty()) {
        return "";
    }
    std::string scheme = parsed.scheme();
    std::string authority = parsed.authority();
    for (char& ch : scheme) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    for (char& ch : authority) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return scheme + "://" + authority;
}

static bool
webview_has_tls_error(WebKitWebView* webview)
{
    if (!webview) {
        return true;
    }
    const char* uri_cstr = webkit_web_view_get_uri(webview);
    if (!uri_cstr || uri_cstr[0] == '\0') {
        return true;
    }
    orion::Uri parsed = orion::Uri::parse_strict(uri_cstr);
    if (parsed.known_scheme() == orion::Uri::Scheme::https) {
        GTlsCertificate* cert = nullptr;
        GTlsCertificateFlags tls_errors = G_TLS_CERTIFICATE_NO_FLAGS;
        const gboolean has_tls = webkit_web_view_get_tls_info(webview, &cert, &tls_errors);
        if (!has_tls || tls_errors != G_TLS_CERTIFICATE_NO_FLAGS) {
            return true;
        }
    }
    if (ORION_IS_WEBKIT_WEBVIEW(webview)) {
        gint64 status_raw = static_cast<gint64>(orion::TlsStatus::none);
        g_object_get(G_OBJECT(webview), "tls-status", &status_raw, nullptr);
        if (static_cast<orion::TlsStatus>(status_raw) == orion::TlsStatus::failure) {
            return true;
        }
    }
    return false;
}

static bool
password_item_allowed_for_page(const orion::Uri& page_uri, const orion::PasswordItemDto& item)
{
    const auto page_scheme = page_uri.known_scheme();
    if (page_scheme != orion::Uri::Scheme::https && page_scheme != orion::Uri::Scheme::http) {
        return false;
    }

    orion::Uri item_uri = orion::Uri::parse_strict(item.url.c_str());
    const auto item_scheme = item_uri.known_scheme();

    if (page_scheme == orion::Uri::Scheme::http) {
        // Never downgrade https:// (or schemeless) credentials onto plaintext http://.
        // Only allow an exact http:// saved origin with exact host match.
        if (item_scheme != orion::Uri::Scheme::http) {
            return false;
        }
        const std::string page_host = normalize_host_for_autofill(page_uri.authority());
        const std::string item_host = normalize_host_for_autofill(item_uri.authority());
        return !page_host.empty() && page_host == item_host;
    }

    return item_scheme == orion::Uri::Scheme::https ||
           item_scheme == orion::Uri::Scheme::http ||
           item_scheme == orion::Uri::Scheme::empty;
}

static bool
generate_csprng_password(size_t length, std::string* out_password)
{
    if (!out_password || length == 0) {
        return false;
    }
    static constexpr char kCharset[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    static constexpr size_t kCharsetLen = sizeof(kCharset) - 1; // 62
    static constexpr unsigned int kUnbiasedLimit = 256U - (256U % kCharsetLen); // 248

    std::string password;
    password.reserve(length);

    uint8_t buf[64];
    while (password.size() < length) {
        ssize_t n = ::getrandom(buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        for (ssize_t i = 0; i < n && password.size() < length; ++i) {
            if (static_cast<unsigned int>(buf[i]) < kUnbiasedLimit) {
                password.push_back(kCharset[static_cast<size_t>(buf[i]) % kCharsetLen]);
            }
        }
    }

    volatile uint8_t* p = buf;
    for (size_t i = 0; i < sizeof(buf); ++i) {
        p[i] = 0;
    }

    *out_password = std::move(password);
    return true;
}

static void
fill_username_password_from_item_id(MainWindow* win, orion::TabId tab_id, orion::PasswordItemId item_id)
{
    if (!win) {
        return;
    }

    orion::log_debug(
        "fill_username_password_from_item_id: tab_id=%lld password_item_id=%lld",
        tab_id.value,
        item_id.value
    );

    OrionWebviewTabContent* tab_content = main_window_get_orion_webview_tab_content_by_tab_id(win, tab_id);
    if (!tab_content || !tab_content->content_webview) {
        orion::log_warning(
            "fill_username_password_from_item_id: cannot find tab content for tab_id=%lld",
            tab_id.value
        );
        return;
    }

    if (webview_has_tls_error(tab_content->content_webview)) {
        orion::log_warning("fill_username_password_from_item_id: refusing autofill on page with TLS error");
        return;
    }

    const std::string expected_origin = webview_canonical_origin(tab_content->content_webview);
    if (expected_origin.empty()) {
        orion::log_warning("fill_username_password_from_item_id: refusing autofill on page without valid origin");
        return;
    }
    const char* initial_uri_cstr = webkit_web_view_get_uri(tab_content->content_webview);
    orion::Uri initial_uri = orion::Uri::parse_strict(initial_uri_cstr ? initial_uri_cstr : "");

    orion::gtk::WeakRefWrapper webview_weak = tab_content->content_webview;
    orion::gtk::WeakRefWrapper win_weak = win;
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);

    global_core_api->get_password_items({item_id},
    [item_id, webview_weak, win_weak, profile_id, expected_origin, initial_uri](orion::GetPasswordItemsReply reply){
        VERIFY_LOG(reply.err);

        if (reply.items.empty()) {
            orion::log_warning("fill_username_password_from_item_id: cannot find password item id %lld",
                item_id.value
            );
            return;
        }
        orion::PasswordItemDto item = reply.items[0];
        if (!password_item_allowed_for_page(initial_uri, item)) {
            orion::log_warning("fill_username_password_from_item_id: refusing scheme-incompatible password autofill");
            return;
        }

        auto win_strong = win_weak.lock();
        if (!win_strong) return;

        std::string site_label = item.url;
        orion::Uri parsed = orion::Uri::parse_strict(item.url.c_str());
        if (!parsed.authority().empty()) {
            site_label = parsed.authority();
        }
        std::string subtitle = site_label;
        if (!item.username.empty()) {
            subtitle = subtitle.empty() ? item.username : (subtitle + " — " + item.username);
        }

        orion::auth::authenticate_user_async(
            orion::auth::UserAuthRequest{
                .parent = GTK_WIDGET(win_strong.get()),
                .title = "Autofill Password",
                .subtitle = std::move(subtitle),
                .action_label = "Autofill",
            },
            [webview_weak, profile_id, expected_origin, item = std::move(item)](orion::auth::UserAuthResult auth_result) {
                if (!auth_result.verified) {
                    return;
                }

                global_core_api->get_setting(profile_id, orion::settings::passwords::submit_form_automatically,
                [webview_weak, expected_origin, item](orion::GetSettingReply<bool> setting_reply){
                    VERIFY_LOG(setting_reply.err);

                    auto webview_strong = webview_weak.lock();
                    if (!webview_strong) return;
                    WebKitWebView* webview = WEBKIT_WEB_VIEW(webview_strong.get());

                    // Re-verify origin and TLS state after async authentication to prevent TOCTOU autofill.
                    if (webview_has_tls_error(webview)) {
                        orion::log_warning("fill_username_password_from_item_id: aborting autofill due to TLS error after auth");
                        return;
                    }
                    const std::string current_origin = webview_canonical_origin(webview);
                    if (current_origin != expected_origin) {
                        orion::log_warning(
                            "fill_username_password_from_item_id: origin changed after auth (%s -> %s); aborting autofill",
                            expected_origin.c_str(),
                            current_origin.c_str()
                        );
                        return;
                    }

                    fill_username_password(AutofillQuery{
                        .webview = webview,
                        .username = item.username.c_str(),
                        .password = item.password.c_str(),
                        .auto_submit = setting_reply.value,
                        .skip_username = false,
                    });
                });
            });
    });
}

static void
suggest_new_password_for_webview(WebKitWebView* webview, bool copy_to_clipboard)
{
    if (!webview) {
        return;
    }

    std::string password;
    if (!generate_csprng_password(16, &password)) {
        orion::log_error("suggest_new_password_for_webview: failed to generate cryptographic random password");
        return;
    }

    orion::log_debug("suggest_new_password_for_webview: generated CSPRNG password of length %zu", password.size());

    if (copy_to_clipboard) {
        GdkDisplay* display = gdk_display_get_default();
        GdkClipboard* clipboard = gdk_display_get_clipboard(display);
        gdk_clipboard_set_text(clipboard, password.c_str());
    }

    fill_username_password(AutofillQuery{
        .webview = webview,
        .username = "",
        .password = password,
        .auto_submit = false,
        .skip_username = true,
    });
}

static void
open_fill_password_dialog_for_tab(MainWindow* win, orion::TabId tab_id, const std::string& initial_search = "")
{
    if (!win) {
        return;
    }

    OrionWebviewTabContent* initial_content = main_window_get_orion_webview_tab_content_by_tab_id(win, tab_id);
    if (!initial_content || !initial_content->content_webview ||
        webview_has_tls_error(initial_content->content_webview)) {
        orion::log_warning("open_fill_password_dialog_for_tab: refusing to open password dialog for tab with missing webview or TLS error");
        return;
    }
    const std::string expected_origin = webview_canonical_origin(initial_content->content_webview);
    if (expected_origin.empty()) {
        return;
    }

    FillPasswordDialogResultCb result_cb = [](std::string username, std::string password, gpointer user_data)->bool{
        AutofillCbData* data = static_cast<AutofillCbData*>(user_data);
        defer([data]{ delete data; });

        orion::log_debug("FillPasswordDialogResultCb: credentials submitted for autofill");
        
        OrionWebviewTabContent* content = main_window_get_orion_webview_tab_content_by_tab_id(data->win, data->tab_id);
        if (!content || !content->content_webview) {
            orion::log_warning("open_fill_password_dialog: cannot find tab content for tab_id=%lld",
                data->tab_id.value
            );
            return false;
        }

        if (webview_has_tls_error(content->content_webview) ||
            webview_canonical_origin(content->content_webview) != data->expected_origin) {
            orion::log_warning("open_fill_password_dialog: origin changed or TLS error active; aborting autofill");
            return false;
        }

        MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
        orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);
        orion::gtk::WeakRefWrapper webview_weak(content->content_webview);
        std::string expected_origin_copy = data->expected_origin;

        global_core_api->get_setting(profile_id, orion::settings::passwords::submit_form_automatically,
            [webview_weak, username, password, expected_origin_copy](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);

                auto webview_strong = webview_weak.lock();
                if (!webview_strong) return;
                WebKitWebView* webview = WEBKIT_WEB_VIEW(webview_strong.get());

                if (webview_has_tls_error(webview) ||
                    webview_canonical_origin(webview) != expected_origin_copy) {
                    orion::log_warning("open_fill_password_dialog: origin changed or TLS error active before fill; aborting");
                    return;
                }

                fill_username_password(AutofillQuery{
                    .webview = webview,
                    .username = username,
                    .password = password,
                    .auto_submit = reply.value,
                    .skip_username = false,
                });
            });
        return true;
    };

    AutofillCbData* cb_data = new AutofillCbData{
        .tab_id = tab_id,
        .win = win,
        .expected_origin = expected_origin,
    };

    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(fill_password_dialog_new(result_cb, cb_data));
    if (!initial_search.empty()) {
        fill_password_dialog_set_search_text(dialog, initial_search.c_str());
    }
    adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(win));
}

enum class AutofillType
{
    unknown,
    username,
    password,
};

struct AutofillPopoverParams
{
    OrionWebviewTabContent* tab_content;
    int widget_x;
    int widget_top_y;
    int input_width;
    int input_height;
    AutofillType type;
};

struct AutofillButtonActionData
{
    orion::gtk::WeakRefWrapper popover_weak;
    orion::gtk::WeakRefWrapper win_weak;
    orion::gtk::WeakRefWrapper webview_weak;
    orion::TabId tab_id{};
    orion::PasswordItemId item_id{};
    bool copy_to_clipboard = false;
};

struct AutofillPopoverState
{
    orion::gtk::WeakRefWrapper popover_weak;
    orion::gtk::WeakRefWrapper win_weak;
    orion::gtk::WeakRefWrapper webview_weak;
    orion::TabId tab_id{};
    orion::ProfileId profile_id{};
    orion::Uri page_uri{};
    std::string expected_origin;
    AutofillType type = AutofillType::unknown;
    int raw_widget_x = 0;
    int raw_widget_top_y = 0;
    int input_width = 0;
    int input_height = 1;
    std::vector<orion::PasswordItemDto> site_items;

    GtkWidget* container = nullptr;
    GtkEntry* search_entry = nullptr;
    GtkWidget* creds_scroll = nullptr;
    GtkWidget* creds_box = nullptr;
    GtkWidget* empty_label = nullptr;
    GtkWidget* creds_sep = nullptr;
    GtkWidget* first_cred_btn = nullptr;
    GtkWidget* first_action_btn = nullptr;
    GtkWidget* passwords_btn = nullptr;

    uint64_t search_gen = 0;
    guint search_debounce_id = 0;
};

static void
destroy_autofill_popover_state(gpointer data)
{
    auto* state = static_cast<AutofillPopoverState*>(data);
    if (!state) {
        return;
    }
    if (state->search_debounce_id != 0) {
        g_source_remove(state->search_debounce_id);
        state->search_debounce_id = 0;
    }
    delete state;
}

static void
destroy_autofill_button_data(gpointer data, GClosure* /*closure*/)
{
    delete static_cast<AutofillButtonActionData*>(data);
}

static std::string
trim_autofill_query(const char* raw)
{
    if (!raw) {
        return "";
    }
    std::string s(raw);
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

static bool
autofill_widget_or_descendant_focused(GtkWidget* widget)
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

static void
autofill_entry_append_unichar(GtkEntry* entry, gunichar ch)
{
    if (!entry || ch == 0) {
        return;
    }
    char utf8[8] = {};
    const int len = g_unichar_to_utf8(ch, utf8);
    if (len <= 0) {
        return;
    }
    const char* cur = gtk_editable_get_text(GTK_EDITABLE(entry));
    std::string next = cur ? cur : "";
    next.append(utf8, static_cast<size_t>(len));
    gtk_editable_set_text(GTK_EDITABLE(entry), next.c_str());
    gtk_editable_set_position(GTK_EDITABLE(entry), -1);
}

static void
autofill_entry_backspace_char(GtkEntry* entry)
{
    if (!entry) {
        return;
    }
    const char* cur = gtk_editable_get_text(GTK_EDITABLE(entry));
    if (!cur || cur[0] == '\0') {
        return;
    }
    const char* end = cur + std::strlen(cur);
    const char* prev = g_utf8_prev_char(end);
    std::string next(cur, static_cast<size_t>(prev - cur));
    gtk_editable_set_text(GTK_EDITABLE(entry), next.c_str());
    gtk_editable_set_position(GTK_EDITABLE(entry), -1);
}

static void
on_autofill_credential_row_clicked(GtkButton* /*btn*/, gpointer user_data)
{
    auto* data = static_cast<AutofillButtonActionData*>(user_data);
    if (auto pop = data->popover_weak.lock()) {
        gtk_popover_popdown(GTK_POPOVER(pop.get()));
    }
    if (auto win = data->win_weak.lock()) {
        fill_username_password_from_item_id(MAIN_WINDOW(win.get()), data->tab_id, data->item_id);
    }
}

static void
on_autofill_open_passwords_clicked(GtkButton* /*btn*/, gpointer user_data)
{
    auto* data = static_cast<AutofillButtonActionData*>(user_data);
    std::string initial_search;
    if (auto pop = data->popover_weak.lock()) {
        if (auto* state = static_cast<AutofillPopoverState*>(g_object_get_data(G_OBJECT(pop.get()), "orion-autofill-state"))) {
            if (state->search_entry) {
                initial_search = trim_autofill_query(gtk_editable_get_text(GTK_EDITABLE(state->search_entry)));
            }
        }
        gtk_popover_popdown(GTK_POPOVER(pop.get()));
    }
    if (auto win = data->win_weak.lock()) {
        open_fill_password_dialog_for_tab(MAIN_WINDOW(win.get()), data->tab_id, initial_search);
    }
}

static void
on_autofill_suggest_password_clicked(GtkButton* /*btn*/, gpointer user_data)
{
    auto* data = static_cast<AutofillButtonActionData*>(user_data);
    if (auto pop = data->popover_weak.lock()) {
        gtk_popover_popdown(GTK_POPOVER(pop.get()));
    }
    if (auto wv = data->webview_weak.lock()) {
        suggest_new_password_for_webview(WEBKIT_WEB_VIEW(wv.get()), data->copy_to_clipboard);
    }
}

static GtkWidget*
build_autofill_action_row(const char* icon_name, const char* label_text)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "orion-autofill-action");
    gtk_widget_set_hexpand(btn, TRUE);
    gtk_widget_set_focus_on_click(btn, FALSE);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);

    GtkWidget* icon = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 14);
    gtk_widget_add_css_class(icon, "orion-autofill-icon");
    gtk_box_append(GTK_BOX(row), icon);

    GtkWidget* label = gtk_label_new(label_text);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_add_css_class(label, "orion-autofill-action-label");
    gtk_box_append(GTK_BOX(row), label);

    gtk_button_set_child(GTK_BUTTON(btn), row);
    return btn;
}

static GtkWidget*
build_autofill_credential_row(const orion::PasswordItemDto& item)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "orion-autofill-row");
    gtk_widget_set_hexpand(btn, TRUE);
    gtk_widget_set_focus_on_click(btn, FALSE);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);

    GtkWidget* icon = gtk_image_new_from_icon_name("key4-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 15);
    gtk_widget_add_css_class(icon, "orion-autofill-icon");
    gtk_box_append(GTK_BOX(row), icon);

    GtkWidget* text_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(text_col, TRUE);
    gtk_widget_set_valign(text_col, GTK_ALIGN_CENTER);

    const std::string primary = item.username.empty() ? std::string(_("Saved Password")) : item.username;
    GtkWidget* primary_lbl = gtk_label_new(primary.c_str());
    gtk_label_set_xalign(GTK_LABEL(primary_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(primary_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(primary_lbl), 30);
    gtk_widget_add_css_class(primary_lbl, "orion-autofill-primary");
    gtk_box_append(GTK_BOX(text_col), primary_lbl);

    orion::Uri item_uri = orion::Uri::parse_strict(item.url.c_str());
    std::string secondary = item_uri.authority();
    if (secondary.empty()) {
        secondary = item.url;
    }
    if (!item.verification_code.empty()) {
        secondary += " · 2FA";
    }
    if (!secondary.empty()) {
        GtkWidget* secondary_lbl = gtk_label_new(secondary.c_str());
        gtk_label_set_xalign(GTK_LABEL(secondary_lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(secondary_lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(secondary_lbl), 34);
        gtk_widget_add_css_class(secondary_lbl, "orion-autofill-secondary");
        gtk_box_append(GTK_BOX(text_col), secondary_lbl);
    }

    gtk_box_append(GTK_BOX(row), text_col);
    gtk_button_set_child(GTK_BUTTON(btn), row);
    return btn;
}

static void
update_autofill_popover_anchor(AutofillPopoverState* state, int est_width)
{
    if (!state) {
        return;
    }
    auto pop_strong = state->popover_weak.lock();
    auto wv_strong = state->webview_weak.lock();
    if (!pop_strong || !wv_strong) {
        return;
    }
    GtkPopover* popover = GTK_POPOVER(pop_strong.get());
    GtkWidget* webview = GTK_WIDGET(wv_strong.get());

    int pop_w = std::max(120, est_width);
    if (state->container) {
        int cmin = 0;
        int cnat = 0;
        gtk_widget_measure(state->container, GTK_ORIENTATION_HORIZONTAL, -1, &cmin, &cnat, nullptr, nullptr);
        if (std::max(cmin, cnat) > 0) {
            // Account for popover contents padding/border
            pop_w = std::max(pop_w, std::max(cmin, cnat) + 12);
        }
    }

    const int wv_w = gtk_widget_get_width(webview);
    const int wv_h = gtk_widget_get_height(webview);
    constexpr int kEdgeMargin = 8;

    int clamped_x = std::max(0, state->raw_widget_x);
    GtkRoot* root = gtk_widget_get_root(webview);
    if (root && GTK_IS_WIDGET(root)) {
        GtkWidget* root_widget = GTK_WIDGET(root);
        const int root_w = gtk_widget_get_width(root_widget);
        graphene_point_t zero = GRAPHENE_POINT_INIT(0.0f, 0.0f);
        graphene_point_t wv_in_root{};
        if (root_w > 0 && gtk_widget_compute_point(webview, root_widget, &zero, &wv_in_root)) {
            const double desired_root_x = static_cast<double>(wv_in_root.x) + static_cast<double>(state->raw_widget_x);
            const double min_root_x = static_cast<double>(kEdgeMargin);
            const double max_root_x = std::max(min_root_x, static_cast<double>(root_w - kEdgeMargin - pop_w));
            const double clamped_root_x = std::clamp(desired_root_x, min_root_x, max_root_x);
            clamped_x = static_cast<int>(std::lround(clamped_root_x - static_cast<double>(wv_in_root.x)));
        } else if (wv_w > 0) {
            const int max_x = (wv_w > pop_w + kEdgeMargin) ? (wv_w - pop_w - kEdgeMargin) : kEdgeMargin;
            clamped_x = std::clamp(state->raw_widget_x, kEdgeMargin, std::max(kEdgeMargin, max_x));
        }
    } else if (wv_w > 0) {
        const int max_x = (wv_w > pop_w + kEdgeMargin) ? (wv_w - pop_w - kEdgeMargin) : kEdgeMargin;
        clamped_x = std::clamp(state->raw_widget_x, kEdgeMargin, std::max(kEdgeMargin, max_x));
    }

    const int clamped_top_y = (wv_h > 0)
        ? std::clamp(state->raw_widget_top_y, 4, std::max(4, wv_h - 4))
        : std::max(0, state->raw_widget_top_y);
    const int max_h = (wv_h > clamped_top_y) ? (wv_h - clamped_top_y) : 1;
    const int clamped_h = std::clamp(state->input_height, 1, std::max(1, max_h));
    const int max_w = (wv_w > clamped_x) ? (wv_w - clamped_x) : 1;
    const int clamped_w = std::clamp(state->input_width, 1, std::max(1, max_w));

    // Anchor to the full input bounding rect so GTK_POS_BOTTOM sits cleanly below the
    // input and automatic upward flips sit cleanly ABOVE the input's top edge.
    GdkRectangle anchor = {
        .x = clamped_x,
        .y = clamped_top_y,
        .width = clamped_w,
        .height = clamped_h,
    };
    gtk_popover_set_pointing_to(popover, &anchor);
}

static void
rebuild_autofill_credential_rows(
    AutofillPopoverState* state,
    const std::vector<orion::PasswordItemDto>& items,
    bool is_searching)
{
    if (!state || !state->creds_box) {
        return;
    }
    auto pop_strong = state->popover_weak.lock();
    auto win_strong = state->win_weak.lock();
    auto wv_strong = state->webview_weak.lock();
    if (!pop_strong || !win_strong || !wv_strong) {
        return;
    }
    GtkPopover* popover = GTK_POPOVER(pop_strong.get());
    MainWindow* win = MAIN_WINDOW(win_strong.get());
    WebKitWebView* webview = WEBKIT_WEB_VIEW(wv_strong.get());

    while (GtkWidget* child = gtk_widget_get_first_child(state->creds_box)) {
        gtk_box_remove(GTK_BOX(state->creds_box), child);
    }
    state->first_cred_btn = nullptr;

    for (const orion::PasswordItemDto& item : items) {
        GtkWidget* btn = build_autofill_credential_row(item);
        auto* cb_data = new AutofillButtonActionData{
            .popover_weak = orion::gtk::WeakRefWrapper(popover),
            .win_weak = orion::gtk::WeakRefWrapper(win),
            .webview_weak = orion::gtk::WeakRefWrapper(webview),
            .tab_id = state->tab_id,
            .item_id = item.id,
        };
        g_signal_connect_data(
            btn,
            "clicked",
            G_CALLBACK(on_autofill_credential_row_clicked),
            cb_data,
            destroy_autofill_button_data,
            static_cast<GConnectFlags>(0)
        );
        gtk_box_append(GTK_BOX(state->creds_box), btn);
        if (!state->first_cred_btn) {
            state->first_cred_btn = btn;
        }
    }

    const bool has_items = !items.empty();
    if (state->creds_scroll) {
        gtk_widget_set_visible(state->creds_scroll, has_items);
    }
    if (state->empty_label) {
        gtk_widget_set_visible(state->empty_label, is_searching && !has_items);
    }
    if (state->creds_sep) {
        gtk_widget_set_visible(state->creds_sep, has_items || is_searching);
    }

    if (gtk_widget_get_visible(GTK_WIDGET(popover))) {
        const int est_w = (state->search_entry && gtk_widget_get_visible(GTK_WIDGET(state->search_entry)))
            ? std::clamp(state->input_width, 260, 320)
            : (has_items ? std::clamp(state->input_width, 220, 320) : (state->type == AutofillType::password ? 240 : 160));
        update_autofill_popover_anchor(state, est_w);
        gtk_popover_present(popover);
    }
}

static std::vector<orion::PasswordItemDto>
filter_autofill_site_items(const std::vector<orion::PasswordItemDto>& site_items, const std::string& query)
{
    std::vector<orion::PasswordItemDto> out;
    out.reserve(site_items.size());
    for (const auto& item : site_items) {
        if (orion::str::contains_case_insensitive(item.username, query) ||
            orion::str::contains_case_insensitive(item.url, query)) {
            out.push_back(item);
        }
    }
    return out;
}

static gboolean
on_autofill_search_debounce_timeout(gpointer user_data)
{
    auto* state = static_cast<AutofillPopoverState*>(user_data);
    if (!state) {
        return G_SOURCE_REMOVE;
    }
    state->search_debounce_id = 0;

    auto pop_strong = state->popover_weak.lock();
    if (!pop_strong || !state->search_entry) {
        return G_SOURCE_REMOVE;
    }

    const std::string trimmed = trim_autofill_query(gtk_editable_get_text(GTK_EDITABLE(state->search_entry)));
    if (trimmed.empty()) {
        return G_SOURCE_REMOVE;
    }

    const uint64_t gen = state->search_gen;
    orion::gtk::WeakRefWrapper pop_weak = state->popover_weak;
    orion::GetPasswordItemIdsQuery query{
        .profile_id = state->profile_id,
        .search_text = trimmed,
    };

    global_core_api->get_password_item_ids(query, [pop_weak, gen, trimmed](orion::GetPasswordItemIdsReply reply) {
        VERIFY_LOG(reply.err);

        auto pop_check = pop_weak.lock();
        if (!pop_check) return;
        auto* st = static_cast<AutofillPopoverState*>(g_object_get_data(G_OBJECT(pop_check.get()), "orion-autofill-state"));
        if (!st || st->search_gen != gen) {
            return;
        }

        auto apply_items = [pop_weak, gen, trimmed](const std::vector<orion::PasswordItemDto>& remote_items) {
            auto pop_s = pop_weak.lock();
            if (!pop_s) return;
            auto* s = static_cast<AutofillPopoverState*>(g_object_get_data(G_OBJECT(pop_s.get()), "orion-autofill-state"));
            if (!s || s->search_gen != gen) {
                return;
            }
            auto wv_s = s->webview_weak.lock();
            if (!wv_s) return;
            WebKitWebView* wv = WEBKIT_WEB_VIEW(wv_s.get());
            if (webview_has_tls_error(wv) || webview_canonical_origin(wv) != s->expected_origin) {
                return;
            }

            static constexpr size_t kMaxSearchResults = 30;
            std::vector<orion::PasswordItemDto> merged;
            std::unordered_set<int64_t> seen_ids;
            merged.reserve(std::min(kMaxSearchResults, s->site_items.size() + remote_items.size()));

            // Prioritize site-matching credentials first
            for (const auto& item : filter_autofill_site_items(s->site_items, trimmed)) {
                if (merged.size() >= kMaxSearchResults) break;
                if (seen_ids.insert(item.id.value).second) {
                    merged.push_back(item);
                }
            }
            // Append matching credentials from all saved & iCloud Keychain entries
            for (const auto& item : remote_items) {
                if (merged.size() >= kMaxSearchResults) break;
                if (!password_item_allowed_for_page(s->page_uri, item)) {
                    continue;
                }
                if (seen_ids.insert(item.id.value).second) {
                    merged.push_back(item);
                }
            }

            rebuild_autofill_credential_rows(s, merged, /*is_searching=*/true);
        };

        if (reply.ids.empty()) {
            apply_items({});
            return;
        }

        static constexpr size_t kMaxFetchIds = 40;
        std::vector<orion::PasswordItemId> capped_ids = std::move(reply.ids);
        if (capped_ids.size() > kMaxFetchIds) {
            capped_ids.resize(kMaxFetchIds);
        }

        global_core_api->get_password_items(capped_ids, [apply_items = std::move(apply_items)](orion::GetPasswordItemsReply items_reply) {
            VERIFY_LOG(items_reply.err);
            apply_items(items_reply.items);
        });
    });

    return G_SOURCE_REMOVE;
}

static void
on_autofill_search_changed(GtkEditable* editable, gpointer user_data)
{
    auto* state = static_cast<AutofillPopoverState*>(user_data);
    if (!state) {
        return;
    }

    if (state->search_debounce_id != 0) {
        g_source_remove(state->search_debounce_id);
        state->search_debounce_id = 0;
    }
    ++state->search_gen;

    const std::string trimmed = trim_autofill_query(gtk_editable_get_text(editable));
    if (trimmed.empty()) {
        rebuild_autofill_credential_rows(state, state->site_items, /*is_searching=*/false);
        return;
    }

    // Immediate local filter for zero-latency feedback on site credentials
    rebuild_autofill_credential_rows(state, filter_autofill_site_items(state->site_items, trimmed), /*is_searching=*/true);

    // Debounced search across all saved + iCloud Keychain credentials
    state->search_debounce_id = g_timeout_add(60, on_autofill_search_debounce_timeout, state);
}

static void
reveal_and_focus_autofill_search(AutofillPopoverState* state)
{
    if (!state || !state->search_entry) {
        return;
    }
    auto pop_strong = state->popover_weak.lock();
    if (!pop_strong) {
        return;
    }
    GtkPopover* popover = GTK_POPOVER(pop_strong.get());

    if (!gtk_widget_get_visible(GTK_WIDGET(state->search_entry))) {
        gtk_widget_set_visible(GTK_WIDGET(state->search_entry), TRUE);
        gtk_widget_remove_css_class(GTK_WIDGET(popover), "orion-autofill-compact");
        const int search_w = std::clamp(state->input_width, 260, 320);
        gtk_widget_set_size_request(state->container, search_w, -1);
        update_autofill_popover_anchor(state, search_w);
        gtk_popover_present(popover);
    }

    gtk_widget_grab_focus(GTK_WIDGET(state->search_entry));
    gtk_editable_set_position(GTK_EDITABLE(state->search_entry), -1);
}

static void
on_autofill_popover_motion(
    GtkEventControllerMotion* /*controller*/,
    double /*x*/,
    double /*y*/,
    gpointer user_data)
{
    GtkWidget* popover = GTK_WIDGET(user_data);
    if (popover && !gtk_widget_has_css_class(popover, "orion-autofill-hover-ready")) {
        gtk_widget_add_css_class(popover, "orion-autofill-hover-ready");
    }
}

static gboolean
on_autofill_popover_key_pressed(
    GtkEventControllerKey* /*controller*/,
    guint keyval,
    guint /*keycode*/,
    GdkModifierType state_mods,
    gpointer user_data)
{
    GtkWidget* popover_widget = GTK_WIDGET(user_data);
    if (!popover_widget) {
        return FALSE;
    }
    auto* state = static_cast<AutofillPopoverState*>(g_object_get_data(G_OBJECT(popover_widget), "orion-autofill-state"));
    if (!state) {
        return FALSE;
    }

    // Escape always dismisses the popover and returns focus to the webpage input
    if (keyval == GDK_KEY_Escape) {
        gtk_popover_popdown(GTK_POPOVER(popover_widget));
        if (auto wv = state->webview_weak.lock()) {
            gtk_widget_grab_focus(GTK_WIDGET(wv.get()));
        }
        return TRUE;
    }

    const GdkModifierType mods = static_cast<GdkModifierType>(
        state_mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)
    );

    // Ctrl+F reveals and focuses the inline search box
    if ((state_mods & GDK_CONTROL_MASK) && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        reveal_and_focus_autofill_search(state);
        gtk_editable_select_region(GTK_EDITABLE(state->search_entry), 0, -1);
        return TRUE;
    }

    const bool search_focused = state->search_entry &&
        autofill_widget_or_descendant_focused(GTK_WIDGET(state->search_entry));

    if (search_focused) {
        if (mods == 0 && keyval == GDK_KEY_Down) {
            gtk_widget_add_css_class(popover_widget, "orion-autofill-kb-nav");
            GtkWidget* target = (state->first_cred_btn && gtk_widget_get_visible(state->first_cred_btn))
                ? state->first_cred_btn
                : state->first_action_btn;
            if (target) {
                gtk_widget_grab_focus(target);
            }
            return TRUE;
        }
        if (mods == 0 && (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter)) {
            if (state->first_cred_btn && gtk_widget_get_visible(state->first_cred_btn)) {
                gtk_widget_activate(state->first_cred_btn);
                return TRUE;
            }
            if (state->passwords_btn) {
                gtk_widget_activate(state->passwords_btn);
                return TRUE;
            }
        }
        // Let GtkEntry handle normal typing, BackSpace, cursor keys, paste, etc.
        return FALSE;
    }

    // Focus is on one of the popover rows/buttons
    if (keyval == GDK_KEY_Up && mods == 0 &&
        state->search_entry && gtk_widget_get_visible(GTK_WIDGET(state->search_entry))) {
        GtkWidget* first_row = (state->first_cred_btn && gtk_widget_get_visible(state->first_cred_btn))
            ? state->first_cred_btn
            : state->first_action_btn;
        if (first_row && autofill_widget_or_descendant_focused(first_row)) {
            gtk_widget_grab_focus(GTK_WIDGET(state->search_entry));
            gtk_editable_set_position(GTK_EDITABLE(state->search_entry), -1);
            return TRUE;
        }
    }

    if (keyval == GDK_KEY_Down || keyval == GDK_KEY_Up ||
        keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab) {
        gtk_widget_add_css_class(popover_widget, "orion-autofill-kb-nav");
        return FALSE;
    }

    // Type-to-search: starting to type immediately opens & populates inline search
    if (mods == 0) {
        if (keyval == GDK_KEY_BackSpace && state->search_entry &&
            gtk_widget_get_visible(GTK_WIDGET(state->search_entry))) {
            autofill_entry_backspace_char(state->search_entry);
            gtk_widget_grab_focus(GTK_WIDGET(state->search_entry));
            gtk_editable_set_position(GTK_EDITABLE(state->search_entry), -1);
            return TRUE;
        }
        const gunichar uni = gdk_keyval_to_unicode(keyval);
        if (uni != 0 && !g_unichar_iscntrl(uni) && !g_unichar_isspace(uni)) {
            reveal_and_focus_autofill_search(state);
            autofill_entry_append_unichar(state->search_entry, uni);
            return TRUE;
        }
    }

    return FALSE;
}

static void
present_populated_autofill_popover(
    OrionWebviewTabContent* tab_content,
    MainWindow* win,
    WebKitWebView* webview,
    orion::TabId tab_id,
    orion::ProfileId profile_id,
    const orion::Uri& page_uri,
    const std::string& expected_origin,
    int widget_x,
    int widget_top_y,
    int input_width,
    int input_height,
    AutofillType type,
    const std::vector<orion::PasswordItemDto>& filtered_items)
{
    if (!tab_content || !win || !webview) {
        return;
    }
    if (!orion::gtk::is_widget_safe_for_popover_parent(GTK_WIDGET(webview))) {
        return;
    }

    // Dismiss any prior popover without invalidating our generation counter
    if (tab_content->autofill_popover) {
        GtkPopover* old_popover = tab_content->autofill_popover;
        tab_content->autofill_popover = nullptr;
        tab_content->is_autofill_popover_showing = false;
        gtk_popover_popdown(old_popover);
        g_idle_add_full(G_PRIORITY_LOW, unparent_widget_later, g_object_ref(old_popover), g_object_unref);
    }

    GtkPopover* popover = GTK_POPOVER(gtk_popover_new());
    gtk_widget_add_css_class(GTK_WIDGET(popover), "orion-autofill-popover");
    if (filtered_items.empty() && type != AutofillType::password) {
        gtk_widget_add_css_class(GTK_WIDGET(popover), "orion-autofill-compact");
    }

    GtkWidget* container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(container, "orion-autofill-list");

    // Inline type-to-search entry: hidden initially to keep the popover ultra-compact,
    // revealed instantaneously as soon as the user starts typing or presses Ctrl+F.
    GtkWidget* search_entry = gtk_entry_new();
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(search_entry), GTK_ENTRY_ICON_PRIMARY, "loupe-large-symbolic");
    gtk_entry_set_placeholder_text(GTK_ENTRY(search_entry), _("Search passwords…"));
    gtk_widget_set_hexpand(search_entry, TRUE);
    gtk_widget_set_margin_start(search_entry, 4);
    gtk_widget_set_margin_end(search_entry, 4);
    gtk_widget_set_margin_top(search_entry, 2);
    gtk_widget_set_margin_bottom(search_entry, 4);
    gtk_widget_set_visible(search_entry, FALSE);
    gtk_box_append(GTK_BOX(container), search_entry);

    GtkWidget* creds_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget* creds_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(creds_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(creds_scroll), TRUE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(creds_scroll), TRUE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(creds_scroll), 0);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(creds_scroll), 240);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(creds_scroll), creds_box);
    gtk_widget_set_visible(creds_scroll, FALSE);
    gtk_box_append(GTK_BOX(container), creds_scroll);

    GtkWidget* empty_label = gtk_label_new(_("No matching passwords"));
    gtk_label_set_xalign(GTK_LABEL(empty_label), 0.0f);
    gtk_widget_add_css_class(empty_label, "orion-autofill-secondary");
    gtk_widget_set_margin_start(empty_label, 10);
    gtk_widget_set_margin_end(empty_label, 10);
    gtk_widget_set_margin_top(empty_label, 6);
    gtk_widget_set_margin_bottom(empty_label, 6);
    gtk_widget_set_visible(empty_label, FALSE);
    gtk_box_append(GTK_BOX(container), empty_label);

    GtkWidget* creds_sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(creds_sep, "orion-autofill-sep");
    gtk_widget_set_visible(creds_sep, FALSE);
    gtk_box_append(GTK_BOX(container), creds_sep);

    GtkWidget* first_action_btn = nullptr;
    if (type == AutofillType::password) {
        GtkWidget* suggest_btn = build_autofill_action_row("ph-sparkle-symbolic", _("Suggest Strong Password"));
        auto* suggest_data = new AutofillButtonActionData{
            .popover_weak = orion::gtk::WeakRefWrapper(popover),
            .win_weak = orion::gtk::WeakRefWrapper(win),
            .webview_weak = orion::gtk::WeakRefWrapper(webview),
            .tab_id = tab_id,
            .copy_to_clipboard = false,
        };
        g_signal_connect_data(
            suggest_btn,
            "clicked",
            G_CALLBACK(on_autofill_suggest_password_clicked),
            suggest_data,
            destroy_autofill_button_data,
            static_cast<GConnectFlags>(0)
        );
        gtk_box_append(GTK_BOX(container), suggest_btn);
        first_action_btn = suggest_btn;

        GtkWidget* suggest_copy_btn = build_autofill_action_row("edit-copy-symbolic", _("Suggest & Copy Password"));
        auto* suggest_copy_data = new AutofillButtonActionData{
            .popover_weak = orion::gtk::WeakRefWrapper(popover),
            .win_weak = orion::gtk::WeakRefWrapper(win),
            .webview_weak = orion::gtk::WeakRefWrapper(webview),
            .tab_id = tab_id,
            .copy_to_clipboard = true,
        };
        g_signal_connect_data(
            suggest_copy_btn,
            "clicked",
            G_CALLBACK(on_autofill_suggest_password_clicked),
            suggest_copy_data,
            destroy_autofill_button_data,
            static_cast<GConnectFlags>(0)
        );
        gtk_box_append(GTK_BOX(container), suggest_copy_btn);

        GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_add_css_class(sep, "orion-autofill-sep");
        gtk_box_append(GTK_BOX(container), sep);
    }

    const bool has_matches = !filtered_items.empty();
    GtkWidget* passwords_btn = build_autofill_action_row(
        "key4-symbolic",
        has_matches ? _("Other Passwords…") : _("Passwords…")
    );
    auto* open_data = new AutofillButtonActionData{
        .popover_weak = orion::gtk::WeakRefWrapper(popover),
        .win_weak = orion::gtk::WeakRefWrapper(win),
        .webview_weak = orion::gtk::WeakRefWrapper(webview),
        .tab_id = tab_id,
    };
    g_signal_connect_data(
        passwords_btn,
        "clicked",
        G_CALLBACK(on_autofill_open_passwords_clicked),
        open_data,
        destroy_autofill_button_data,
        static_cast<GConnectFlags>(0)
    );
    gtk_box_append(GTK_BOX(container), passwords_btn);
    if (!first_action_btn) {
        first_action_btn = passwords_btn;
    }

    auto* state = new AutofillPopoverState{
        .popover_weak = orion::gtk::WeakRefWrapper(popover),
        .win_weak = orion::gtk::WeakRefWrapper(win),
        .webview_weak = orion::gtk::WeakRefWrapper(webview),
        .tab_id = tab_id,
        .profile_id = profile_id,
        .page_uri = page_uri,
        .expected_origin = expected_origin,
        .type = type,
        .raw_widget_x = widget_x,
        .raw_widget_top_y = widget_top_y,
        .input_width = input_width,
        .input_height = input_height,
        .site_items = filtered_items,
        .container = container,
        .search_entry = GTK_ENTRY(search_entry),
        .creds_scroll = creds_scroll,
        .creds_box = creds_box,
        .empty_label = empty_label,
        .creds_sep = creds_sep,
        .first_cred_btn = nullptr,
        .first_action_btn = first_action_btn,
        .passwords_btn = passwords_btn,
    };
    g_object_set_data_full(G_OBJECT(popover), "orion-autofill-state", state, destroy_autofill_popover_state);

    rebuild_autofill_credential_rows(state, filtered_items, /*is_searching=*/false);
    g_signal_connect(search_entry, "changed", G_CALLBACK(on_autofill_search_changed), state);

    // Match matched-credentials popover width gracefully to the input width (clamped to a refined range).
    const int est_w = has_matches
        ? std::clamp(input_width, 220, 320)
        : (type == AutofillType::password ? 240 : 160);
    if (has_matches) {
        gtk_widget_set_size_request(container, est_w, -1);
    }

    gtk_popover_set_child(popover, container);
    gtk_widget_set_parent(GTK_WIDGET(popover), GTK_WIDGET(webview));

    g_signal_connect(popover, "closed", G_CALLBACK(on_autofill_popover_closed), tab_content);

    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_autofill_popover_key_pressed), popover);
    gtk_widget_add_controller(GTK_WIDGET(popover), key_ctrl);

    GtkEventController* motion_ctrl = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(motion_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(motion_ctrl, "motion", G_CALLBACK(on_autofill_popover_motion), popover);
    gtk_widget_add_controller(GTK_WIDGET(popover), motion_ctrl);

    gtk_widget_set_halign(GTK_WIDGET(popover), GTK_ALIGN_START);
    gtk_popover_set_position(popover, GTK_POS_BOTTOM);
    gtk_popover_set_has_arrow(popover, FALSE);
    gtk_popover_set_autohide(popover, TRUE);
    gtk_popover_set_offset(popover, 0, 4);
    update_autofill_popover_anchor(state, est_w);
    gtk_popover_set_default_widget(popover, nullptr);

    tab_content->autofill_popover = popover;
    tab_content->is_autofill_popover_showing = true;
    gtk_popover_popup(popover);
}

static void
show_autofill_popover(AutofillPopoverParams params)
{
    OrionWebviewTabContent* tab_content = params.tab_content;
    WebKitWebView* webview = tab_content ? tab_content->content_webview : nullptr;
    if (!tab_content || !webview) {
        return;
    }

    if (!orion::gtk::is_widget_safe_for_popover_parent(GTK_WIDGET(webview))) {
        orion::log_warning("show_autofill_popover: webview is not safe for popover parent, not showing popover");
        return;
    }

    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(webview)));
    if (!main_window) {
        orion::log_debug("show_autofill_popover: cannot find main window");
        return;
    }

    if (webview_has_tls_error(webview)) {
        orion::log_warning("show_autofill_popover: refusing to offer credentials on page with TLS error");
        return;
    }

    const char* uri_string = webkit_web_view_get_uri(webview);
    orion::Uri uri = orion::Uri::parse_strict(uri_string ? uri_string : "");
    const auto page_scheme = uri.known_scheme();
    if (page_scheme != orion::Uri::Scheme::https && page_scheme != orion::Uri::Scheme::http) {
        orion::log_debug("show_autofill_popover: skipping autofill for non-HTTP(S) scheme");
        return;
    }

    const std::string expected_origin = webview_canonical_origin(webview);
    if (expected_origin.empty()) {
        return;
    }

    // Supersede any in-flight request and dismiss any currently visible popover cleanly
    // (e.g., when moving focus from Username to Password input).
    dismiss_autofill_popover(tab_content);
    const uint64_t request_gen = tab_content->autofill_request_gen;

    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);
    orion::GetPasswordItemIdsQuery query{
        .profile_id = profile_id,
        .authority = uri.authority(),
    };
    orion::TabId tab_id = main_window_get_current_tab_id(main_window);

    orion::gtk::WeakRefWrapper tab_weak(tab_content);
    orion::gtk::WeakRefWrapper win_weak(main_window);
    orion::gtk::WeakRefWrapper webview_weak(webview);

    const int widget_x = params.widget_x;
    const int widget_top_y = params.widget_top_y;
    const int input_width = params.input_width;
    const int input_height = params.input_height;
    const AutofillType type = params.type;

    // Fetch matching credentials FIRST so the popover is constructed at its exact final size
    // before popping up on Wayland (preventing empty-surface height bloat & stale alignment).
    global_core_api->get_password_item_ids(query,
    [tab_weak, win_weak, webview_weak, tab_id, profile_id, widget_x, widget_top_y, input_width, input_height, type, uri, expected_origin, request_gen](orion::GetPasswordItemIdsReply reply){
        VERIFY_LOG(reply.err);

        auto present_with_items = [tab_weak, win_weak, webview_weak, tab_id, profile_id, widget_x, widget_top_y, input_width, input_height, type, uri, expected_origin, request_gen](const std::vector<orion::PasswordItemDto>& raw_items) {
            auto tab_strong = tab_weak.lock();
            if (!tab_strong) return;
            OrionWebviewTabContent* tc = ORION_WEBVIEW_TAB_CONTENT(tab_strong.get());
            if (tc->autofill_request_gen != request_gen) {
                return;
            }

            auto win_strong = win_weak.lock();
            if (!win_strong) return;
            MainWindow* win = MAIN_WINDOW(win_strong.get());

            auto webview_strong = webview_weak.lock();
            if (!webview_strong) return;
            WebKitWebView* wv = WEBKIT_WEB_VIEW(webview_strong.get());

            if (webview_has_tls_error(wv) || webview_canonical_origin(wv) != expected_origin) {
                return;
            }

            std::vector<orion::PasswordItemDto> filtered_items;
            filtered_items.reserve(raw_items.size());
            for (const orion::PasswordItemDto& item : raw_items) {
                if (password_item_allowed_for_page(uri, item)) {
                    filtered_items.push_back(item);
                }
            }

            present_populated_autofill_popover(
                tc,
                win,
                wv,
                tab_id,
                profile_id,
                uri,
                expected_origin,
                widget_x,
                widget_top_y,
                input_width,
                input_height,
                type,
                filtered_items
            );
        };

        if (reply.ids.empty()) {
            present_with_items({});
            return;
        }

        global_core_api->get_password_items(reply.ids,
        [present_with_items = std::move(present_with_items)](orion::GetPasswordItemsReply items_reply){
            VERIFY_LOG(items_reply.err);
            present_with_items(items_reply.items);
        });
    });
}

static void
on_input_focus_message(WebKitUserContentManager* mgr, JSCValue* message, gpointer user_data)
{
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);

    if (!jsc_value_is_object(message)) {
        return;
    }

    JSCValue* type = jsc_value_object_get_property(message, "type");
    defer([type]{ g_object_unref(type); });

    JSCValue* html_type = jsc_value_object_get_property(message, "htmlType");
    defer([html_type]{ g_object_unref(html_type); });

    JSCValue* x_val = jsc_value_object_get_property(message, "x");
    defer([x_val]{ g_object_unref(x_val); });

    JSCValue* y_val = jsc_value_object_get_property(message, "y");
    defer([y_val]{ g_object_unref(y_val); });

    JSCValue* scroll_x_val = jsc_value_object_get_property(message, "scrollX");
    defer([scroll_x_val]{ g_object_unref(scroll_x_val); });

    JSCValue* scroll_y_val = jsc_value_object_get_property(message, "scrollY");
    defer([scroll_y_val]{ g_object_unref(scroll_y_val); });

    JSCValue* width_val = jsc_value_object_get_property(message, "width");
    defer([width_val]{ g_object_unref(width_val); });

    JSCValue* height_val = jsc_value_object_get_property(message, "height");
    defer([height_val]{ g_object_unref(height_val); });

    std::string type_str = orion::jsc::value_to_string(type);
    std::string html_type_str = orion::jsc::value_to_string(html_type);

    const double page_x = jsc_value_to_double(x_val);
    const double page_y = jsc_value_to_double(y_val);
    const double scroll_x = jsc_value_to_double(scroll_x_val);
    const double scroll_y = jsc_value_to_double(scroll_y_val);
    const double width = jsc_value_to_double(width_val);
    const double height = jsc_value_to_double(height_val);

    double zoom = tab_content->content_webview ? webkit_web_view_get_zoom_level(tab_content->content_webview) : 1.0;
    if (!(zoom > 0.1 && zoom < 10.0)) {
        zoom = 1.0;
    }

    double top_inset = 0.0;
#if defined(WEBKIT_HAS_OBSCURED_CONTENT_INSETS)
    if (tab_content->content_webview) {
        top_inset = webkit_web_view_get_top_content_inset(tab_content->content_webview);
    }
#endif

    // Convert CSS viewport coordinates to WebView widget coordinates (accounting for obscured top inset).
    const int widget_x = static_cast<int>(std::lround((page_x - scroll_x) * zoom));
    const int widget_top_y = static_cast<int>(std::lround(top_inset + (page_y - scroll_y) * zoom));
    const int input_width = std::max(1, static_cast<int>(std::lround(width * zoom)));
    const int input_height = std::max(1, static_cast<int>(std::lround(height * zoom)));

    orion::log_debug("focused input: page_xy=(%.1f,%.1f) scroll_xy=(%.1f,%.1f) w=%.1f h=%.1f zoom=%.2f widget_rect=(%d,%d %dx%d) htmlType=%s type=%s",
        page_x, page_y, scroll_x, scroll_y, width, height, zoom, widget_x, widget_top_y, input_width, input_height, html_type_str.c_str(), type_str.c_str()
    );

    AutofillType autofill_type = AutofillType::unknown;
    if (g_strcmp0(type_str.c_str(), "username") == 0) {
        autofill_type = AutofillType::username;
    } else if (g_strcmp0(type_str.c_str(), "password") == 0) {
        autofill_type = AutofillType::password;
    }

    if (autofill_type == AutofillType::unknown) {
        orion::log_verbose("autofill: focused input is of unknown type, not showing popover");
        return;
    }

    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(tab_content)));
    if (!main_window) {
        return;
    }
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);
    orion::gtk::WeakRefWrapper tab_content_weak(tab_content);

    global_core_api->get_setting(
        profile_id, orion::settings::passwords::offer_to_autofill_passwords_from_orion_keychain,
    [tab_content_weak, widget_x, widget_top_y, input_width, input_height, autofill_type](orion::GetSettingReply<bool> reply){
        VERIFY_LOG(reply.err);

        if (!reply.value) {
            orion::log_debug("autofill is disabled in settings, not showing popover");
            return;
        }

        auto tab_content_strong = tab_content_weak.lock();
        if (!tab_content_strong) return;
        OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(tab_content_strong.get());
        
        AutofillPopoverParams params {
            .tab_content = tab_content,
            .widget_x = widget_x,
            .widget_top_y = widget_top_y,
            .input_width = input_width,
            .input_height = input_height,
            .type = autofill_type,
        };
        
        // Show popover
        show_autofill_popover(params);
    });
}

static void
register_autofill_input_focus_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    // Register a script message handler named "inputFocus"
    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "inputFocus",
        AUTOFILL_WORLD
    );

    g_signal_connect_object(
        mgr, "script-message-received::inputFocus", G_CALLBACK(on_input_focus_message), tab_content, G_CONNECT_DEFAULT
    );
}

// custom webpage console.log, console.error, console.warn etc. handler
static void
on_console_redirect_message(WebKitUserContentManager* mgr, JSCValue* message, gpointer user_data)
{
    if (!show_console_redirect_messages) {
        return;
    }

    JSCValue* level_val = jsc_value_object_get_property(message, "level");
    defer([level_val]{ g_object_unref(level_val); });

    JSCValue* msg_val = jsc_value_object_get_property(message, "message");
    defer([msg_val]{ g_object_unref(msg_val); });

    orion::log_debug("on_console_redirect_message: level=%s message=%s",
        orion::jsc::value_to_string(level_val).c_str(),
        orion::jsc::value_to_string(msg_val).c_str()
    );
}





static orion::CssClass
reader_shadow_enabled_to_background_color_css(orion::settings::ReaderModeBorderShadowEnabled enabled)
{
    if(enabled == orion::settings::ReaderModeBorderShadowEnabled::on)
    {
        return {
            "background-colors-style-id",
            R"(
                html.paper body.white {
                    background-color: rgb(230, 230, 230);
                }
                html.paper body.sepia {
                    background-color: rgb(224, 216, 200);
                }
                html.paper body.gray {
                    background-color: rgb(50, 50, 51);
                }
                html.paper body.night {
                    background-color: black;
                }
            )"};
    }
    else
    {
        return {
            "background-colors-style-id",
            R"(
                html.paper body.white {
                    background-color: white;
                }
                html.paper body.sepia {
                    background-color: rgb(248, 241, 227);
                }
                html.paper body.gray {
                    background-color: rgb(74, 74, 77);
                }
                html.paper body.night {
                    background-color: rgb(18, 18, 18);
                }
            )"};
    }
}

static orion::CssClass
reader_shadow_enabled_to_paper_shadow_css(orion::settings::ReaderModeBorderShadowEnabled enabled)
{
    switch(enabled)
    {
        case orion::settings::ReaderModeBorderShadowEnabled::not_set:
            return {"reader-shadow-style-id", ""};
        case orion::settings::ReaderModeBorderShadowEnabled::on:
            return {
                "reader-shadow-style-id",
                R"(
                    html.paper body .white #article, html.paper body.sepia #article {
                        box-shadow: 0px 6px 12px 3px var(--paper-shadow-color);
                    }
                    html.paper body.gray #article {
                        box-shadow: 0px 6px 12px 3px rgba(0, 0, 0, 0.24);
                    }
                    html.paper body.night #article {
                        outline: 1px solid #272727;
                    }
                )"};
        case orion::settings::ReaderModeBorderShadowEnabled::off:
            return {"reader-shadow-style-id",""};
    }
    orion::log_error("text_alignment_to_css(): bad enum value");
    return {"reader-shadow-style-id",""};
}

static std::string
text_alignment_to_css(orion::settings::TextAlignment alignment)
{
    switch(alignment)
    {
        case orion::settings::TextAlignment::not_set:
            return "left";
        case orion::settings::TextAlignment::left:
            return "left";
        case orion::settings::TextAlignment::justify:
            return "justify";
    }
    orion::log_error("text_alignment_to_css(): bad enum value");
    return "left";
}

static std::string
background_type_to_css(orion::settings::ReaderModeBackgroundType type)
{
    switch(type)
    {
        case orion::settings::ReaderModeBackgroundType::not_set:
            return "white";
        case orion::settings::ReaderModeBackgroundType::white:
            return "white";
        case orion::settings::ReaderModeBackgroundType::sepia:
            return "sepia";
        case orion::settings::ReaderModeBackgroundType::gray:
            return "gray";
        case orion::settings::ReaderModeBackgroundType::night:
            return "night";
    }
    orion::log_error("text_alignment_to_css(): bad enum value");
    return "left";
}

static gboolean
downwards_animation_tick_callback(GtkWidget* widget, GdkFrameClock* clock, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(widget);

    if(content->start_animation_on_next_frame)
    {
        content->start_animation_on_next_frame = false;
        gint64 animation_duration_accounted_for_by_progress = 
            READER_MODE_TRANSITION_DURATION_US * (1.0f - content->reader_mode_upwards_coverage);
        content->animation_start_time = gdk_frame_clock_get_frame_time(clock) - animation_duration_accounted_for_by_progress;
        return G_SOURCE_CONTINUE;
    }

    gint64 current_time = gdk_frame_clock_get_frame_time(clock);

    float upwards_progress = (float)(READER_MODE_TRANSITION_DURATION_US-current_time+content->animation_start_time)
        /READER_MODE_TRANSITION_DURATION_US;
    content->reader_mode_upwards_coverage = std::clamp(upwards_progress, 0.0f, 1.0f);

    if(current_time - content->animation_start_time >= READER_MODE_TRANSITION_DURATION_US)
    {
        content->reader_mode_upwards_coverage = 0.0f;
        gtk_widget_set_visible(GTK_WIDGET(content->reader_mode_webview), false);
        content->anim_cb_id = 0;
        return G_SOURCE_REMOVE;
    }
    gtk_widget_queue_allocate(widget);

    return G_SOURCE_CONTINUE;
}

static void
orion_webview_tab_content_hide_reader_mode_webview(OrionWebviewTabContent* self)
{
    if(self->reader_mode_is_shown)
    {
        gtk_widget_set_visible(GTK_WIDGET(self->reader_mode_webview), true);
        if(self->anim_cb_id)
        {
            gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->anim_cb_id);
        }
        self->anim_cb_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), downwards_animation_tick_callback, NULL, NULL);
        self->start_animation_on_next_frame = true;
        self->reader_mode_is_shown = false;
    }
}

static gboolean
upwards_animation_tick_callback(GtkWidget* widget, GdkFrameClock* clock, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(widget);

    if(content->start_animation_on_next_frame)
    {
        content->start_animation_on_next_frame = false;
        gint64 animation_duration_accounted_for_by_progress = READER_MODE_TRANSITION_DURATION_US * content->reader_mode_upwards_coverage;
        content->animation_start_time = gdk_frame_clock_get_frame_time(clock) - animation_duration_accounted_for_by_progress;
        return G_SOURCE_CONTINUE;
    }

    gint64 current_time = gdk_frame_clock_get_frame_time(clock);
    float progress = (float)(current_time-content->animation_start_time)/READER_MODE_TRANSITION_DURATION_US;
    content->reader_mode_upwards_coverage = std::clamp(progress, 0.0f, 1.0f);
    gtk_widget_queue_allocate(widget);
    if(current_time - content->animation_start_time >= READER_MODE_TRANSITION_DURATION_US)
    {
        content->anim_cb_id = 0;
        return G_SOURCE_REMOVE;
    }

    return G_SOURCE_CONTINUE;
}

static void
orion_webview_tab_content_show_reader_mode_webview(OrionWebviewTabContent* self)
{
    if(!self->reader_mode_is_shown)
    {
        gtk_widget_set_visible(GTK_WIDGET(self->reader_mode_webview), true);
        if(self->anim_cb_id)
        {
            gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->anim_cb_id);
        }
        self->anim_cb_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), upwards_animation_tick_callback, NULL, NULL);
        self->start_animation_on_next_frame = true;
        self->reader_mode_is_shown = true;
    }
    if(!self->reader_mode_enabled)
    {
        self->reader_mode_enabled = true;
        self->webview_is_reader_mode_enabled = true;
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_READER_MODE_ENABLED]);
    }
}

static void
reader_mode_init_cb(WebKitUserContentManager* mgr, JSCValue* val, OrionWebviewTabContent* content)
{
    if(!jsc_value_is_string(val))
    {
        orion::log_error("reader_mode_init_cb() got none string value");
        return;
    }

    char* epoch = jsc_value_to_string(val);
    defer([epoch]{ g_free(epoch); });
    if(content->cpp_data.current_reader_epoch == epoch)
    {
        content->last_webview_page_was_readered = true;
        orion_webview_tab_content_show_webview(content);
    }
}

static gboolean
on_reader_mode_webview_decide_policy(OrionWebkitWebview* view, WebKitPolicyDecision* decision, 
    WebKitPolicyDecisionType type, OrionWebviewTabContent* content)
{
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        WebKitNavigationPolicyDecision* nav_decision = WEBKIT_NAVIGATION_POLICY_DECISION(decision);
        WebKitNavigationAction* nav_action = webkit_navigation_policy_decision_get_navigation_action(nav_decision);
        WebKitNavigationType nav_type = webkit_navigation_action_get_navigation_type(nav_action);
        
        switch(nav_type)
        {
            case WEBKIT_NAVIGATION_TYPE_OTHER:
                return FALSE;
            case WEBKIT_NAVIGATION_TYPE_LINK_CLICKED:
                {
                    webkit_policy_decision_ignore(decision);
                    WebKitURIRequest* request = webkit_navigation_action_get_request(nav_action);
                    orion_webview_tab_content_load_uri(content, orion::Uri::parse_strict(webkit_uri_request_get_uri(request)));
                    return TRUE;
                }
            default:
                webkit_policy_decision_ignore(decision);
                return TRUE;
        }
    }

    return FALSE;
}

static void
handle_reader_mode_message_received(OrionWebviewTabContent* self, JSCValue* val)
{
    if(!jsc_value_is_string(val))
    {
        return;
    }

    char* val_c_string = jsc_value_to_string(val);
    defer([val_c_string]{ g_free(val_c_string); });

    if(0 == g_strcmp0(val_c_string, "bodyClicked"))
    {
        if(!self->reader_mode_enabled) return;
        
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
        if(!win) return;
        orion::ProfileId profile_id = main_window_get_current_profile_id(win);
        orion::Uri uri = orion_webview_tab_content_get_uri(self);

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
    else
    {
        orion::log_error("handle_reader_mode_message_received(): got invalid string \"%s\"", val_c_string);
    }
}

static void
on_reader_template_script_changed(gpointer user_data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(user_data);

    self->reader_mode_template_script_invalid = true;
}

static void
orion_webview_tab_content_reader_mode_webview_obtained(OrionWebviewTabContent* self, WebViewRef new_webview)
{
    self->reader_mode_webview = WEBKIT_WEB_VIEW(new_webview.release());

    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(self->reader_mode_webview);
    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "readerMode",
        READABILITY_SCRIPT_WORLD
    );
    g_signal_connect_object(
        mgr, "script-message-received::readerMode", G_CALLBACK(handle_reader_mode_message_received), self, G_CONNECT_SWAPPED
    );
    webkit_user_content_manager_add_style_sheet(mgr, orion_app_get_reader_mode_font_style_sheet());

    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    if(win)
    {
        self->prev_reader_template_script = webkit_user_script_ref(main_window_get_reader_template_script(win));
        webkit_user_content_manager_add_script(mgr, self->prev_reader_template_script);
    }
    GtkExpression* root_expression = gtk_property_expression_new(orion_webview_tab_content_get_type(), NULL, "root");
    GtkExpression* script_expression = gtk_property_expression_new(MAIN_WINDOW_TYPE, root_expression, "reader-template-script");
    self->reader_template_script_watch = gtk_expression_watch(script_expression, self, on_reader_template_script_changed, self, NULL);
    g_clear_pointer(&script_expression, gtk_expression_unref);
    webkit_user_content_manager_register_script_message_handler(mgr, "readerInitialised", READABILITY_SCRIPT_WORLD);
    g_signal_connect_object(mgr, "script-message-received::readerInitialised", G_CALLBACK(reader_mode_init_cb), self, G_CONNECT_DEFAULT);


    g_object_bind_property(self, "can-go-back", self->reader_mode_webview, "can-go-back", G_BINDING_SYNC_CREATE);
    g_object_bind_property(self, "can-go-forward", self->reader_mode_webview, "can-go-forward", G_BINDING_SYNC_CREATE);

    g_signal_connect_data(self->reader_mode_webview, "go-back", G_CALLBACK(orion_webview_tab_content_go_back), self, NULL, G_CONNECT_SWAPPED);
    g_signal_connect_data(self->reader_mode_webview, "go-forward", G_CALLBACK(orion_webview_tab_content_go_forward), self, NULL, G_CONNECT_SWAPPED);

    g_signal_connect(self->reader_mode_webview, "decide-policy", G_CALLBACK(on_reader_mode_webview_decide_policy), self);
    g_signal_connect_object(
        webkit_web_view_get_find_controller(self->reader_mode_webview), "found-text",
        G_CALLBACK(on_find_controller_found_text), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        webkit_web_view_get_find_controller(self->reader_mode_webview), "failed-to-find-text",
        G_CALLBACK(on_find_controller_failed_to_find_text), self, G_CONNECT_DEFAULT
    );

    gtk_widget_set_parent(GTK_WIDGET(self->reader_mode_webview), GTK_WIDGET(self));
}

static std::string
escape_js_string_literal(std::string_view input)
{
    std::string out;
    out.reserve(input.size() + 16);
    out.push_back('"');
    for (size_t i = 0; i < input.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        // Escape UTF-8 U+2028 (E2 80 A8) and U+2029 (E2 80 A9) line terminators.
        if (ch == 0xE2 && i + 2 < input.size() &&
            static_cast<unsigned char>(input[i + 1]) == 0x80) {
            const unsigned char b2 = static_cast<unsigned char>(input[i + 2]);
            if (b2 == 0xA8) {
                out += "\\u2028";
                i += 2;
                continue;
            }
            if (b2 == 0xA9) {
                out += "\\u2029";
                i += 2;
                continue;
            }
        }
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\'': out += "\\u0027"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '<':  out += "\\u003c"; break;
            case '>':  out += "\\u003e"; break;
            default:
                if (ch < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

static bool
is_safe_reader_attr_url(std::string_view val)
{
    size_t start = 0;
    while (start < val.size() && static_cast<unsigned char>(val[start]) <= 0x20) {
        ++start;
    }
    val.remove_prefix(start);
    if (val.empty()) {
        return true;
    }
    std::string scheme;
    bool found_colon = false;
    size_t colon_pos = 0;
    for (size_t i = 0; i < val.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(val[i]);
        if (ch == '/' || ch == '?' || ch == '#') {
            break;
        }
        if (ch == '&') {
            // Reject HTML-entity obfuscated schemes before any path delimiter.
            return false;
        }
        if (ch == ':') {
            found_colon = true;
            colon_pos = i;
            break;
        }
        if (ch > 0x20) {
            scheme.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    if (!found_colon) {
        return true; // Relative URL
    }
    if (scheme == "http" || scheme == "https" || scheme == "mailto" || scheme == "tel") {
        return true;
    }
    if (scheme == "data") {
        std::string rest;
        for (size_t i = colon_pos + 1; i < val.size() && rest.size() < 24; ++i) {
            const unsigned char ch = static_cast<unsigned char>(val[i]);
            if (ch > 0x20) {
                rest.push_back(static_cast<char>(std::tolower(ch)));
            }
        }
        return rest.rfind("image/png", 0) == 0 ||
               rest.rfind("image/jpeg", 0) == 0 ||
               rest.rfind("image/jpg", 0) == 0 ||
               rest.rfind("image/gif", 0) == 0 ||
               rest.rfind("image/webp", 0) == 0 ||
               rest.rfind("image/avif", 0) == 0 ||
               rest.rfind("image/bmp", 0) == 0 ||
               rest.rfind("image/x-icon", 0) == 0;
    }
    return false;
}

static std::string
sanitize_reader_html(std::string_view html)
{
    auto is_blocked_container = [](std::string_view tag) {
        return tag == "script" || tag == "iframe" || tag == "object" || tag == "applet";
    };
    auto is_blocked_void = [](std::string_view tag) {
        return tag == "embed" || tag == "base" || tag == "meta" || tag == "link";
    };
    auto is_url_attr = [](std::string_view attr) {
        return attr == "href" || attr == "src" || attr == "xlink:href" ||
               attr == "action" || attr == "formaction" || attr == "poster" ||
               attr == "background" || attr == "data";
    };

    std::string out;
    out.reserve(html.size());
    const size_t n = html.size();
    size_t i = 0;

    while (i < n) {
        if (html[i] != '<') {
            out.push_back(html[i++]);
            continue;
        }
        // Strip HTML comments.
        if (i + 4 <= n && html.compare(i, 4, "<!--") == 0) {
            const size_t end_comment = html.find("-->", i + 4);
            i = (end_comment == std::string_view::npos) ? n : (end_comment + 3);
            continue;
        }
        // Strip processing instructions / doctypes.
        if (i + 1 < n && (html[i + 1] == '!' || html[i + 1] == '?')) {
            const size_t end_tag = html.find('>', i + 2);
            i = (end_tag == std::string_view::npos) ? n : (end_tag + 1);
            continue;
        }

        size_t pos = i + 1;
        bool is_closing = false;
        if (pos < n && html[pos] == '/') {
            is_closing = true;
            ++pos;
        }
        const size_t name_start = pos;
        while (pos < n) {
            const unsigned char ch = static_cast<unsigned char>(html[pos]);
            if (std::isalnum(ch) || ch == '-' || ch == ':' || ch == '_') {
                ++pos;
            } else {
                break;
            }
        }
        if (pos == name_start) {
            out += "&lt;";
            ++i;
            continue;
        }

        std::string tag;
        tag.reserve(pos - name_start);
        for (size_t k = name_start; k < pos; ++k) {
            tag.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(html[k]))));
        }

        // Find end of tag, respecting quoted attribute values.
        size_t tag_end = pos;
        char quote = '\0';
        while (tag_end < n) {
            const char c = html[tag_end];
            if (quote != '\0') {
                if (c == quote) {
                    quote = '\0';
                }
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
            ++tag_end;
        }
        const size_t next_i = (tag_end < n) ? (tag_end + 1) : n;

        if (is_closing) {
            if (!is_blocked_container(tag) && !is_blocked_void(tag)) {
                out += "</";
                out += tag;
                out.push_back('>');
            }
            i = next_i;
            continue;
        }

        bool self_closing = false;
        size_t attr_end = tag_end;
        while (attr_end > pos && std::isspace(static_cast<unsigned char>(html[attr_end - 1]))) {
            --attr_end;
        }
        if (attr_end > pos && html[attr_end - 1] == '/') {
            self_closing = true;
            --attr_end;
        }

        if (is_blocked_container(tag)) {
            i = next_i;
            if (!self_closing) {
                // Skip container body until matching closing tag.
                const std::string close_needle = "</" + tag;
                while (i < n) {
                    if (html[i] == '<' && i + close_needle.size() <= n) {
                        bool match = true;
                        for (size_t m = 0; m < close_needle.size(); ++m) {
                            if (static_cast<char>(std::tolower(static_cast<unsigned char>(html[i + m]))) != close_needle[m]) {
                                match = false;
                                break;
                            }
                        }
                        if (match) {
                            const size_t after = i + close_needle.size();
                            if (after == n || html[after] == '>' || std::isspace(static_cast<unsigned char>(html[after]))) {
                                const size_t close_gt = html.find('>', after);
                                i = (close_gt == std::string_view::npos) ? n : (close_gt + 1);
                                break;
                            }
                        }
                    }
                    ++i;
                }
            }
            continue;
        }

        if (is_blocked_void(tag)) {
            i = next_i;
            continue;
        }

        out.push_back('<');
        out += tag;

        // Parse and filter attributes.
        size_t a = pos;
        while (a < attr_end) {
            while (a < attr_end && (std::isspace(static_cast<unsigned char>(html[a])) || html[a] == '/')) {
                ++a;
            }
            if (a >= attr_end) {
                break;
            }
            const size_t aname_start = a;
            while (a < attr_end && !std::isspace(static_cast<unsigned char>(html[a])) && html[a] != '=' && html[a] != '/') {
                ++a;
            }
            std::string attr_name;
            attr_name.reserve(a - aname_start);
            for (size_t k = aname_start; k < a; ++k) {
                attr_name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(html[k]))));
            }

            while (a < attr_end && std::isspace(static_cast<unsigned char>(html[a]))) {
                ++a;
            }
            bool has_val = false;
            std::string_view attr_val;
            if (a < attr_end && html[a] == '=') {
                has_val = true;
                ++a;
                while (a < attr_end && std::isspace(static_cast<unsigned char>(html[a]))) {
                    ++a;
                }
                if (a < attr_end && (html[a] == '"' || html[a] == '\'')) {
                    const char q = html[a++];
                    const size_t vstart = a;
                    while (a < attr_end && html[a] != q) {
                        ++a;
                    }
                    attr_val = html.substr(vstart, a - vstart);
                    if (a < attr_end && html[a] == q) {
                        ++a;
                    }
                } else {
                    const size_t vstart = a;
                    while (a < attr_end && !std::isspace(static_cast<unsigned char>(html[a]))) {
                        ++a;
                    }
                    attr_val = html.substr(vstart, a - vstart);
                }
            }

            if (attr_name.empty()) {
                continue;
            }
            if (attr_name.rfind("on", 0) == 0 || attr_name == "srcdoc") {
                continue;
            }
            if (has_val && is_url_attr(attr_name) && !is_safe_reader_attr_url(attr_val)) {
                continue;
            }

            out.push_back(' ');
            out += attr_name;
            if (has_val) {
                out += "=\"";
                for (char ch : attr_val) {
                    if (ch == '"') {
                        out += "&quot;";
                    } else {
                        out.push_back(ch);
                    }
                }
                out.push_back('"');
            }
        }

        if (self_closing) {
            out += " />";
        } else {
            out.push_back('>');
        }
        i = next_i;
    }

    return out;
}

static void
orion_webview_tab_content_load_reader_content_html_in_reader_webview(OrionWebviewTabContent* self,
    std::string&& doc, std::string&& origin_uri, std::string&& text_for_initial_offset)
{
    auto handler = [doc = std::move(doc), origin_uri = std::move(origin_uri), text_for_initial_offset = std::move(text_for_initial_offset)](OrionWebviewTabContent* self){
        orion_webview_tab_content_show_reader_mode_webview(self);

        WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(self->reader_mode_webview);
        if(self->prev_reader_init_script)
        {
            webkit_user_content_manager_remove_script(mgr, self->prev_reader_init_script);
            webkit_user_script_unref(self->prev_reader_init_script);
        }

        std::string init_script = std::format(R"(
            window.__epoch = {};
            window.textForInitialOffset = {};
        )",
            escape_js_string_literal(self->cpp_data.current_reader_epoch),
            escape_js_string_literal(text_for_initial_offset));

        self->prev_reader_init_script = webkit_user_script_new_for_world(init_script.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, READABILITY_SCRIPT_WORLD, NULL, NULL);

        webkit_user_content_manager_add_script(mgr, self->prev_reader_init_script);
        //webkit_user_script_unref(self->prev_reader_init_script);
        //user content manager only holds a strong reference to the c++ user script class, not the webkigtk wrapper we user here

        if(self->reader_mode_template_script_invalid)
        {
            if(self->prev_reader_template_script)
            {
                webkit_user_content_manager_remove_script(mgr, self->prev_reader_template_script);
                webkit_user_script_unref(self->prev_reader_template_script);
            }

            GValue val = G_VALUE_INIT;
            g_value_init(&val, WEBKIT_TYPE_USER_SCRIPT);
            if(gtk_expression_watch_evaluate(self->reader_template_script_watch, &val))
            {
                //if we return true, that means we got all the way to the window's property, and main window should never give us NULL here
                self->prev_reader_template_script = webkit_user_script_ref(static_cast<WebKitUserScript*>(g_value_get_boxed(&val)));
                webkit_user_content_manager_add_script(mgr, self->prev_reader_template_script);
            }
            g_value_unset(&val);
        }

        webkit_web_view_load_html(self->reader_mode_webview, doc.c_str(), origin_uri.c_str());
    };

    if(self->reader_mode_webview)
    {
        handler(self);
    }
    else
    {
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
        if(!win)
        {
            orion::log_error("orion_webview_tab_content_run_reader_content_script_in_reader_webview(): tab content not parented");
            return;
        }

        orion::gtk::WeakRefWrapper self_weak(self);
        auto& factory = main_window_get_current_webview_factory(win);
        //slight optimisation to not duplicate webprocesses when possible
        WebViewRef new_webview = factory.web_view_for_content_synchronous(WebViewRef((OpaqueWebView*)g_object_ref(self->content_webview)));
        if(new_webview)
        {
            orion_webview_tab_content_reader_mode_webview_obtained(self, std::move(new_webview));
            handler(self);
        }
        else
        {
            orion::gtk::WeakRefWrapper self_weak(self);
            factory.web_view_for_content([handler = std::move(handler), self_weak](WebViewRef new_webview){
                auto self_strong = self_weak.lock();
                if(!self_strong) return;
                OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());

                orion_webview_tab_content_reader_mode_webview_obtained(self, std::move(new_webview));
                handler(self);
            });
        }
    }
}

static void
handle_reader_data_received(OrionWebviewTabContent* self, JSCValue* val_with_epoch)
{
    GActionMap* win = G_ACTION_MAP(gtk_widget_get_root(GTK_WIDGET(self)));
    if(!win) return;

    auto reader_check_failed = [self](){
        self->last_webview_page_was_readered = false;
        orion_webview_tab_content_hide_reader_mode_webview(self);
        self->is_readerable = false;
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_READERABLE]);
    };

    if (!jsc_value_is_object(val_with_epoch) ||
        !jsc_value_object_has_property(val_with_epoch, "epoch") ||
        !jsc_value_object_has_property(val_with_epoch, "readerData") )
    {
        reader_check_failed();
        return;
    }

    
    {
        JSCValue* epoch_val = jsc_value_object_get_property(val_with_epoch, "epoch");
        if(!jsc_value_is_string(epoch_val))
        {
            reader_check_failed();
            return;
        }
        char* epoch_str = jsc_value_to_string(epoch_val);
        defer([epoch_str]{ g_free(epoch_str); });
        if(self->cpp_data.current_reader_epoch != epoch_str)
        {
            //stale data check, doesn't need to invalidate current reader mode enabled state
            return;
        }
    }
    
    JSCValue* val = jsc_value_object_get_property(val_with_epoch, "readerData");
    defer([val]{ g_object_unref(val); });
    if(!jsc_value_is_object(val))
    {
        reader_check_failed();
        return;
    }



    self->is_readerable = true;
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_READERABLE]);


    std::string title{};
    std::string content{};
    std::string byline{};
    std::string text_for_initial_offset{};
    if(jsc_value_object_has_property(val, "title"))
    {
        JSCValue* title_val = jsc_value_object_get_property(val, "title");
        if(jsc_value_is_string(title_val))
        {
            gchar* title_c_str = jsc_value_to_string(title_val);
            title = title_c_str;
            g_free(title_c_str);
        }
        g_object_unref(title_val);
    }

    if(jsc_value_object_has_property(val, "content"))
    {
        JSCValue* content_val = jsc_value_object_get_property(val, "content");
        if(jsc_value_is_string(content_val))
        {
            gchar* content_c_str = jsc_value_to_string(content_val);
            content = content_c_str;
            g_free(content_c_str);
        }
        g_object_unref(content_val);
    }
    
    if(jsc_value_object_has_property(val, "byline"))
    {
        JSCValue* byline_val = jsc_value_object_get_property(val, "byline");
        if(jsc_value_is_string(byline_val))
        {
            gchar* byline_c_str = jsc_value_to_string(byline_val);
            byline = byline_c_str;
            g_free(byline_c_str);
        }
        g_object_unref(byline_val);
    }
    
    if(jsc_value_object_has_property(val, "textForOffset"))
    {
        JSCValue* text_for_offset_val = jsc_value_object_get_property(val, "textForOffset");
        if(jsc_value_is_string(text_for_offset_val))
        {
            gchar* text_for_offset_c_str = jsc_value_to_string(text_for_offset_val);
            text_for_initial_offset = text_for_offset_c_str;
            g_free(text_for_offset_c_str);
        }
        g_object_unref(text_for_offset_val);
    }

    //this uri should be reliable, definitely changes before this fires, and if a new page is loaded afer, we close reader mode anyway
    const gchar* uri_c_string = webkit_web_view_get_uri(self->content_webview);
    std::string uri = uri_c_string?uri_c_string:"";

    GError* err = NULL;
    GBytes* bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/internalHTML/reader_template.html",
        G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
    if(err)
    {
        orion::log_error("%s", err->message);
        g_error_free(err);
        return;
    }

    defer([bytes]{ g_bytes_unref(bytes); });

    gsize len = 0;
    const char* template_data = static_cast<const char*>(g_bytes_get_data(bytes, &(len)));
    std::string_view template_string(template_data, len);

    auto font = orion::gtk::get_enum_action_state<orion::settings::Font>(win, "reader-mode-font-name");

    auto alignment = orion::gtk::get_enum_action_state<orion::settings::TextAlignment>(win, "reader-mode-text-alignment");

    auto background_type = orion::gtk::get_enum_action_state<orion::settings::ReaderModeBackgroundType>(win, "reader-mode-background-type");

    auto reader_border_shadow_enabled = orion::gtk::get_enum_action_state<orion::settings::ReaderModeBorderShadowEnabled>(win, "reader-mode-border-shadow-enabled");

    // Validate READER-URL scheme (allow only http:// or https://) and escape/sanitize all untrusted fields.
    orion::Uri parsed_reader_uri = orion::Uri::parse_strict(uri.c_str());
    const bool valid_reader_url =
        parsed_reader_uri.known_scheme() == orion::Uri::Scheme::http ||
        parsed_reader_uri.known_scheme() == orion::Uri::Scheme::https;
    std::string safe_reader_url = valid_reader_url ? uri : "";
    std::string reader_origin_uri = valid_reader_url ? uri : "about:blank";

    orion::str::PlaceholderMap dict = {
        {"READER-URL", orion::text::escape_html_text(safe_reader_url)},
        {"READER-TITLE", orion::text::escape_html_text(title)},
        {"READER-CONTENT", sanitize_reader_html(content)},
        {"READER-BYLINE", orion::text::escape_html_text(byline)},
        {"READER-BACKGROUND", background_type_to_css(background_type)},
        {"READER-FONTNAME", orion::font_name_to_css_class_name(font)},
        {"READER-FONTFAMILY", orion::font_name_to_css_font_family(font)},
        {"READER-DYSLECTIC-FONT-BASE64", orion_app_get_dyslexic_font_base64()},
        {"READER-TEXTALIGNMENT", text_alignment_to_css(alignment)},
        {"READER-PLATFORM", "mac"},
        {"READER-PAPER-SHADOW-STYLE", reader_shadow_enabled_to_paper_shadow_css(reader_border_shadow_enabled).full_class()},
        {"READER-BACKGROUND-COLORS-CSS", reader_shadow_enabled_to_background_color_css(reader_border_shadow_enabled).full_class()},
    };



    std::string script = orion::str::parse_string_prepend_append_and_replace_placeholders(template_string, "", "", dict, true);

    orion_webview_tab_content_load_reader_content_html_in_reader_webview(self, std::move(script), std::move(reader_origin_uri), std::move(text_for_initial_offset));

    self->cpp_data.prev_font_name = font; //sadly cannot avoid a race condition but it should be unlikely to trigger and makes for an only mild visual issue
}

static void
handle_reader_epoch_received(OrionWebviewTabContent* self, JSCValue* val)
{
    if(!jsc_value_is_string(val))
    {
        orion::log_error("handle_reader_epoch_received(): got non string jscvalue");
        return;
    }

    char* str = jsc_value_to_string(val);
    defer([str]{ g_free(str); });
    self->cpp_data.current_reader_epoch = str;

    self->is_readerable = true;
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_READERABLE]);
    orion_webview_tab_content_check_reader_mode(self);
}

static void
handle_picker_complete_received(OrionWebviewTabContent* self, JSCValue* val)
{   
    if(jsc_value_is_null(val))
    {
        self->element_picker_running = false;
        g_signal_emit(self, obj_signals[SIG_ELEMENT_PICKER_FAIL], 0);
        return;
    }


    if (!jsc_value_is_object(val) ||
        !jsc_value_object_has_property(val, "selector") ||
        !jsc_value_object_has_property(val, "host") ||
        !jsc_value_object_has_property(val, "erase"))
    {
        return;
    }

    JSCValue* selector_val = jsc_value_object_get_property(val, "selector");
    defer([selector_val]{ g_object_unref(selector_val); });
    JSCValue* host_val = jsc_value_object_get_property(val, "host");
    defer([host_val]{ g_object_unref(host_val); });
    JSCValue* erase_val = jsc_value_object_get_property(val, "erase");
    defer([erase_val]{ g_object_unref(erase_val); });

    if(!jsc_value_is_string(selector_val) || !jsc_value_is_string(host_val) || !jsc_value_is_boolean(erase_val))
    {
        return;
    }

    char* selector =  jsc_value_to_string(selector_val);
    char* host =  jsc_value_to_string(host_val);
    defer([selector]{ g_free(selector); });
    defer([host]{ g_free(host); });
    g_signal_emit(self, obj_signals[SIG_ELEMENT_PICKER_PICK], 0, jsc_value_to_boolean(erase_val), selector, host);
}

// This should add a temporary exception for the current website for the current session (until the browser is
// restarted) - this is the behavior of Mac Orion app
static void
on_handle_certificate_warning_allow_once(VisitUnsecureWebsiteDialog* dialog, gpointer user_data)
{
    orion::log_debug("%s", __func__);
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(tab_content));
    if (!win) {
        orion::log_warning("%s: could not get root main window", __func__);
        return;
    }

    // Adapted from main_window_show_certificates_dialog
    GTlsCertificate* certificate = NULL;
    GTlsCertificateFlags tls_errors = static_cast<GTlsCertificateFlags>(0);
    gboolean has_tls_info = webkit_web_view_get_tls_info(
        WEBKIT_WEB_VIEW(tab_content->content_webview), &certificate, &tls_errors);
    if (!has_tls_info) {
        certificate = orion_webkit_webview_get_last_tls_certificate(
            ORION_WEBKIT_WEBVIEW(tab_content->content_webview));
        tls_errors = orion_webkit_webview_get_last_tls_errors(
            ORION_WEBKIT_WEBVIEW(tab_content->content_webview));
    }

    if (!certificate) {
        orion::log_warning("%s: could not get TLS certificate", __func__);
        return;
    }

    WebExtensionWebViewFactory& factory = main_window_get_current_webview_factory(win);
    auto network_session = (WebKitNetworkSession*)factory.network_session();
    std::string website = orion_webkit_webview_get_current_website(ORION_WEBKIT_WEBVIEW(tab_content->content_webview));
    orion::log_debug("%s: temporarily allowing TLS certificate for website %s", __func__, website.c_str());
    webkit_network_session_allow_tls_certificate_for_host(network_session, certificate, website.c_str());
    // Automatically reload the page
    webkit_web_view_reload(WEBKIT_WEB_VIEW(tab_content->content_webview));
}

static void
on_handle_certificate_warning_allow_always(VisitUnsecureWebsiteDialog* dialog, gpointer user_data)
{
    orion::log_debug("%s", __func__);
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(tab_content));
    if (!win) {
        orion::log_warning("%s: could not get root main window", __func__);
        return;
    }
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    std::string website = orion_webkit_webview_get_current_website(ORION_WEBKIT_WEBVIEW(tab_content->content_webview));
    orion::gtk::WeakRefWrapper webview_weak(tab_content->content_webview);

    global_core_api->set_setting(
        profile_id,
        WEBSITE_SETTING(ssl_certificate_validation_setting, website),
        orion::settings::SslCertificateValidationWebsiteSetting::ignore,
        [website,webview_weak](orion::SetSettingReply<orion::settings::SslCertificateValidationWebsiteSetting> reply){
            orion::log_debug(
                "set ssl_certificate_validation_setting to ignore for website %s", website.c_str());

            auto webview_strong = webview_weak.lock();
            if (!webview_strong) return;
            OrionWebkitWebview* webview = ORION_WEBKIT_WEBVIEW(webview_strong.get());

            // Automatically reload the page
            webkit_web_view_reload(WEBKIT_WEB_VIEW(webview));
        });
}

static void
handle_certificate_warning_received(OrionWebviewTabContent* self, JSCValue* val)
{
    if (!self->showing_tls_error_page) {
        orion::log_warning("handle_certificate_warning_received: ignoring message while TLS error page is not shown");
        return;
    }

    if (!jsc_value_is_string(val)) {
        orion::log_warning("handle_certificate_warning_received: received non-string value");
        return;
    }

    char* action_type = jsc_value_to_string(val);
    defer([action_type]{ g_free(action_type); });

    orion::log_debug("handle_certificate_warning_received: action_type=%s", action_type);

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) {
        orion::log_error("handle_certificate_warning_received: could not get root main window");
        return;
    }

    if (0 == g_strcmp0("showCertificate", action_type)) {
        main_window_show_certificates_dialog(win);
    } else if (0 == g_strcmp0("skipCertificateWarning", action_type)) {
        AdwDialog* dialog = visit_unsecure_website_dialog_new();
        g_signal_connect(dialog, "allow-once", G_CALLBACK(on_handle_certificate_warning_allow_once), self);
        g_signal_connect(dialog, "always-allow-for-this-site", G_CALLBACK(on_handle_certificate_warning_allow_always), self);
        adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(win));
    } else {
        orion::log_warning("handle_certificate_warning_received: received unknown action type: %s", action_type);
    }
}

static void
register_console_redirect_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "console",
        NULL // world name
    );

    g_signal_connect(
        mgr, "script-message-received::console", G_CALLBACK(on_console_redirect_message), NULL
    );
}

static void
register_reader_data_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    // Note: auto_reader already embeds readability.js on demand when Reader Mode runs;
    // do NOT pre-inject 112 KB of readability.js at DOCUMENT_START on every page load.
    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "readerData",
        READABILITY_SCRIPT_WORLD
    );

    g_signal_connect_object(
        mgr, "script-message-received::readerData", G_CALLBACK(handle_reader_data_received), tab_content, G_CONNECT_SWAPPED
    );
}

static void
register_reader_epoch_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "readerEpoch",
        READABILITY_SCRIPT_WORLD
    );

    g_signal_connect_object(
        mgr, "script-message-received::readerEpoch", G_CALLBACK(handle_reader_epoch_received), tab_content, G_CONNECT_SWAPPED
    );
}

static void
register_element_picker_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "pickerComplete",
        PAGE_TWEAKS_SCRIPT_WORLD
    );

    g_signal_connect_object(
        mgr, "script-message-received::pickerComplete", G_CALLBACK(handle_picker_complete_received), tab_content, G_CONNECT_SWAPPED
    );
}

static void
register_certificate_warning_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    WebKitUserScript* script = orion_app_get_script(orion::ScriptType::certificate_warning);
    webkit_user_content_manager_add_script(mgr, script);

    // Connect the signal before registering the script message handler to avoid certain issues
    g_signal_connect_object(
        mgr,
        "script-message-received::certificateWarning",
        G_CALLBACK(handle_certificate_warning_received),
        tab_content,
        G_CONNECT_SWAPPED
    );

    if (!webkit_user_content_manager_register_script_message_handler(
        mgr,
        "certificateWarning",
        NULL // world name - explicitly visible from all pages (same on Mac)
    )) {
        orion::log_warning("register_certificate_warning_handler: failed to register script message handler");
    }
}

static void
unregister_certificate_warning_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);
    webkit_user_content_manager_unregister_script_message_handler(
        mgr,
        "certificateWarning",
        NULL // world name
    );
}

static gboolean
on_web_inspector_attach(WebKitWebInspector* inspector, gpointer user_data)
{
    orion::log_verbose("on_web_inspector_attach called");
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    tab_content->web_inspector_is_visible = true;
    return FALSE; // Allow the default behavior to continue (showing the inspector)
}

static void
on_web_inspector_closed(WebKitWebInspector* inspector, gpointer user_data)
{
    orion::log_verbose("on_web_inspector_closed called");
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    tab_content->web_inspector_is_visible = false;
}

static void
register_web_inspector_handler(OrionWebviewTabContent* tab_content)
{
    WebKitWebInspector* inspector = webkit_web_view_get_inspector(WEBKIT_WEB_VIEW(tab_content->content_webview));
    g_signal_connect(inspector, "attach", G_CALLBACK(on_web_inspector_attach), tab_content);
    g_signal_connect(inspector, "closed", G_CALLBACK(on_web_inspector_closed), tab_content);
}

static void
on_form_submit_message(WebKitUserContentManager*, JSCValue*, gpointer user_data)
{
    OrionWebviewTabContent* tab_content = ORION_WEBVIEW_TAB_CONTENT(user_data);

    // extract username and password from message
    orion::log_debug("on_form_submit_message: login form submitted in tab_id=%lld",
        tab_content->id);

    tab_content->is_login_pending = TRUE;

    const char* uri_string = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(tab_content->content_webview));
    tab_content->login_url = std::string(uri_string);
}

static void
register_form_submit_handler(OrionWebviewTabContent* tab_content)
{
    WebKitUserContentManager* mgr = webkit_web_view_get_user_content_manager(tab_content->content_webview);

    // Register a script message handler named "formSubmit"
    webkit_user_content_manager_register_script_message_handler(
        mgr,
        "formSubmit",
        AUTOFILL_WORLD
    );

    g_signal_connect_object(
        mgr, "script-message-received::formSubmit", G_CALLBACK(on_form_submit_message), tab_content, G_CONNECT_DEFAULT
    );
}

static void
apply_reader_mode_setting(
    OrionWebviewTabContent* content,
    const std::string& current_epoch,
    orion::settings::ReaderModeWebsiteSetting setting)
{
    if (!content || !content->content_webview) return;
    if (current_epoch != content->cpp_data.current_reader_epoch) return;

    if (setting == orion::settings::ReaderModeWebsiteSetting::on)
    {
        content->reader_mode_enabled = true;
        content->webview_is_reader_mode_enabled = true;
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_READER_MODE_ENABLED]);
        std::string& script_string = orion_app_get_script_string(orion::ScriptType::auto_reader);

        orion::str::PlaceholderMap map = {
            {"READER-EPOCH", current_epoch}
        };

        std::string parsed_string = orion::str::parse_string_prepend_append_and_replace_placeholders(script_string, "", "", map, false);
        webkit_web_view_evaluate_javascript(content->content_webview, parsed_string.c_str(), parsed_string.length(),
            READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);
    }
    else
    {
        if (content->reader_mode_enabled)
        {
            content->reader_mode_enabled = false;
            g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_READER_MODE_ENABLED]);
        }
        content->last_webview_page_was_readered = false;
        orion_webview_tab_content_hide_reader_mode_webview(content);
    }
}

static void
resolve_reader_mode_from_cache(
    const ProfileReaderModeEntry& entry,
    OrionWebviewTabContent* content,
    const std::string& current_epoch)
{
    // O(1) empty fast-path: zero SQLite queries and zero URI parses when auto-reader is unused.
    if (entry.global_reader_mode != orion::settings::ReaderModeWebsiteSetting::on &&
        entry.site_reader_mode.empty())
    {
        apply_reader_mode_setting(content, current_epoch, orion::settings::ReaderModeWebsiteSetting::off);
        return;
    }

    auto resolved = entry.global_reader_mode;
    if (!entry.site_reader_mode.empty() && content->content_webview)
    {
        if (const char* uri_c_str = webkit_web_view_get_uri(content->content_webview); uri_c_str && uri_c_str[0] != '\0')
        {
            orion::Uri uri = orion::Uri::parse_strict(uri_c_str);
            if (auto it = entry.site_reader_mode.find(uri.authority()); it != entry.site_reader_mode.end())
            {
                resolved = it->second;
            }
        }
    }
    apply_reader_mode_setting(content, current_epoch, resolved);
}

static void
orion_webview_tab_content_check_reader_mode(OrionWebviewTabContent* content)
{
    if (!content->content_webview) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    if(!win) return;
    const char* uri_c_str = webkit_web_view_get_uri(content->content_webview); 
    if(!uri_c_str) return;

    const orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    auto entry = get_or_warm_profile_reader_mode_cache(profile_id);
    if (entry->ready)
    {
        resolve_reader_mode_from_cache(*entry, content, content->cpp_data.current_reader_epoch);
        return;
    }

    orion::gtk::WeakRefWrapper content_weak(content);
    std::string current_epoch = content->cpp_data.current_reader_epoch;
    entry->pending_callbacks.push_back(
        [entry, content_weak, current_epoch = std::move(current_epoch)]() {
            auto content_strong = content_weak.lock();
            if (!content_strong) return;
            resolve_reader_mode_from_cache(
                *entry,
                ORION_WEBVIEW_TAB_CONTENT(content_strong.get()),
                current_epoch);
        });
}

static void
on_webview_resource_load_started(
    WebKitWebView*, WebKitWebResource*, WebKitURIRequest* request, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    const char* uri = webkit_uri_request_get_uri(request);
    if (!uri || uri[0] == '\0')
        return;

    constexpr size_t kMaxSeenResourceHostsPerNavigation = 256;
    const std::string_view raw_host = extract_raw_host_from_uri(uri);
    if (!raw_host.empty())
    {
        if (content->current_page_seen_resource_hosts.find(raw_host) !=
            content->current_page_seen_resource_hosts.end())
        {
            return;
        }
        if (content->current_page_seen_resource_hosts.size() < kMaxSeenResourceHostsPerNavigation)
        {
            content->current_page_seen_resource_hosts.emplace(raw_host);
        }
    }

    std::string domain = orion::registrable_domain_from_uri(uri);
    if (!domain.empty()
        && content->current_page_resource_domains.insert(std::move(domain)).second)
        g_signal_emit(content, obj_signals[SIG_CURRENT_PAGE_RESOURCES_CHANGED], 0);
}

static void
on_webview_load_changed(WebKitWebView* self, WebKitLoadEvent event, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    orion::TabId tab_id = content->id;

    orion::log_verbose("on_webview_load_changed: tab_id=%lld event=%d", tab_id.value, event);

    if (event == WEBKIT_LOAD_STARTED || event == WEBKIT_LOAD_COMMITTED) {
        dismiss_autofill_popover(content);
    }

    if (event == WEBKIT_LOAD_STARTED) {
        if (g_object_get_data(G_OBJECT(self), "orion-tls-error-page-pending") != NULL) {
            content->showing_tls_error_page = TRUE;
        } else {
            content->showing_tls_error_page = FALSE;
        }
        content->current_page_resource_domains.clear();
        content->current_page_seen_resource_hosts.clear();
        g_signal_emit(content, obj_signals[SIG_CURRENT_PAGE_RESOURCES_CHANGED], 0);
    }

    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    if (!main_window) {
        orion::log_verbose("on_webview_load_changed: tab content not yet parented to a window, skipping");
        return;
    }
    
    if (event == WEBKIT_LOAD_STARTED)
    {
        // Content blockers cannot be synced in WEBKIT_LOAD_COMMITTED because it is too late for that
        orion_webview_tab_content_sync_content_blockers(content);
        orion_webview_tab_content_sync_intelligent_tracking_prevention(content);
        orion_webview_tab_content_sync_enable_javascript(content);
    }
    else if (event == WEBKIT_LOAD_COMMITTED)
    {
        if (g_object_get_data(G_OBJECT(self), "orion-tls-error-page-pending") != NULL) {
            g_object_set_data(G_OBJECT(self), "orion-tls-error-page-pending", NULL);
            content->showing_tls_error_page = TRUE;
        } else {
            content->showing_tls_error_page = FALSE;
        }
        content->web_process_terminated = FALSE;
        content->has_committed_load = TRUE;
        content->attempted_bf_restore = FALSE;
        orion::log_verbose(
            "on_webview_load_changed: load committed: tab_id=%lld url=%s",
            tab_id.value,
            webkit_web_view_get_uri(self)
        );

        if(content->is_initial_load)
        {
            content->is_initial_load = false;
            orion_webkit_webview_ignore_next_download(ORION_WEBKIT_WEBVIEW(content->content_webview));
        }
        if(content->next_load_finished_should_show_webview)
        {
            orion_webview_tab_content_show_webview(content);
            content->next_load_finished_should_show_webview = false;
        }
        std::string new_url = std::string(webkit_web_view_get_uri(self));
        if (content->is_login_pending && content->login_url != new_url) {
            // URL changed, login probably succeeded
            orion::log_debug("on_webview_load_changed: login navigation completed in tab_id=%lld",
                tab_id.value);
            content->is_login_pending = FALSE;
            // TODO: ask user whether to save password
        }

        // This is probably the best time to synchronize zoom level for the new page (WEBKIT_LOAD_FINISHED is too late,
        // the page would flicker).
        orion_webview_tab_content_on_uri_initialized_or_changed(content);
    }
    else if (event == WEBKIT_LOAD_FINISHED)
    {
        if (content->edit_text_on_page) {
            evaluate_edit_text_on_page_script(content, content->edit_text_on_page);
        }

        if(content->next_load_finished_should_show_webview)
        {
            orion_webview_tab_content_show_webview(content);
            content->next_load_finished_should_show_webview = false;
        }

        const char* uri_string = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(self));
        orion::Uri uri = orion::Uri::parse_strict(uri_string);
        orion::log_verbose("->URI/loaded: %s", uri.to_string().c_str());
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_BACK]);
        g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_FORWARD]);

        if (content->suppress_next_history_entry) {
            content->suppress_next_history_entry = FALSE;
        } else {
            orion::CreateHistoryEntryQuery history_query;
            history_query.address = uri_string;
            const char* title = webkit_web_view_get_title(WEBKIT_WEB_VIEW(self));
            if(title) history_query.website = title;
            GDateTime* now_utc = g_date_time_new_now_utc();
            history_query.visited_at = orion::UnixTimeUtc64(g_date_time_to_unix(now_utc));
            g_date_time_unref(now_utc);

            const orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);
            if (profile_id.value != 0) {
                history_query.profile_id = profile_id;
                global_core_api->create_history_entry(history_query, [](orion::CreateHistoryEntryReply reply){VERIFY_LOG(reply.err);});
            } else {
                global_core_api->get_tabs({content->id}, [query = std::move(history_query)](orion::GetTabsReply reply) mutable {
                    VERIFY_LOG(reply.err);
                    if(!reply.tabs.size()) return;
                    global_core_api->get_windows({reply.tabs.at(0).window_id}, [query = std::move(query)](orion::GetWindowsReply reply) mutable {
                        VERIFY_LOG(reply.err);
                        if(!reply.windows.size()) return;
                        query.profile_id = reply.windows.at(0).profile_id;
                        global_core_api->create_history_entry(query, [](orion::CreateHistoryEntryReply reply){VERIFY_LOG(reply.err);});
                    });
                });
            }
        }

        //orion_webview_tab_content_set_tab_favicon(content, content->icon);

        if (content->is_login_pending) {
            orion::log_debug("on_webview_load_changed: load finished, login failed");
            content->is_login_pending = FALSE;
        }
        orion_webview_tab_content_save_state(content);
    }

    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_BACK]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_FORWARD]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_URI]);
}

static uint
orion_webview_tab_content_translate_webkit_back_forward_index_to_wrapped(
    OrionWebviewTabContent* self, uint webkit_index)
{
    uint adjustment = 0;
    for(auto& custom_back_forward_list_entry : self->custom_uris_back_forward_list)
    {
        if(custom_back_forward_list_entry.webkit_index<=webkit_index+adjustment)
        {
            adjustment ++;
        }
        else
        {
            break;
        }
    }
    return webkit_index + adjustment;
}

static void
on_webview_back_forward_list_changed(WebKitBackForwardList* self,
    WebKitBackForwardListItem* item_added,
    GList* items_removed,
    gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    GList_autoptr forward_list = webkit_back_forward_list_get_forward_list(self);
    GList_autoptr back_list = webkit_back_forward_list_get_back_list(self);
    
    uint webkit_index = g_list_length(back_list)+1;

    uint wrapped_index = orion_webview_tab_content_translate_webkit_back_forward_index_to_wrapped(content, webkit_index);

    //if item_added == NULL and items_removed==NULL, we just navigated through bf cache, in that case, move webkit index
    if(!item_added)
    {
        if(!items_removed)
        {
            orion::log_verbose("on_webview_back_forward_list_changed(): likely navigated back/forward");
        }
        else
        {
            //NOTE: not implemented because I do not know of a scenario where this should happen
            orion::log_debug("on_webview_back_forward_list_changed(): called with items_removed but not item_added,");
            orion::log_debug("unexpected, likely will break tab state for id %ld", content->id.value);
        }
    }

    //if item_added and items_removed, we either branched, pruned, or somehow both (TODO: is it possible to both branch and prune?)

    //branches should always happen on current item, so forward list should always be empty
    //but technically, the item count removed from the front should be prev_webview_forward_list_len-current_webview_forward_list_len
    
    //the remaining count of items in items_removed should be items that were dropped from the very back
    if(item_added)
    {
        if(!forward_list)
        {
            if(items_removed)
            {
                uint n_pruned_items = g_list_length(items_removed) - (content->prev_webkit_forward_list_len);
                if(n_pruned_items)
                {
                    orion::log_verbose("on_webview_back_forward_list_changed(): likely pruned %u oldest entries", n_pruned_items);
                    
                    //checks whether custom entryindex should be cut off, if so,
                    //does so and expands the range of indexes we should cut off, else downshifts
                    for(auto it = content->custom_uris_back_forward_list.begin(); it != content->custom_uris_back_forward_list.end();)
                    {
                        if(it->webkit_index <= n_pruned_items)
                        {
                            it = content->custom_uris_back_forward_list.erase(it);
                            content->back_forward_list_len--;
                            n_pruned_items++;
                        }
                        else
                        {
                            it->webkit_index -= n_pruned_items;
                            ++it;
                        }
                    }
                }
                if(content->prev_webkit_forward_list_len)
                {
                    orion::log_verbose("on_webview_back_forward_list_changed(): likely branched, dropping %u entries", content->prev_webkit_forward_list_len);
                    //drops all custom entries that have an index equal or higher to new wrapped index
                    for(auto it = content->custom_uris_back_forward_list.begin(); it != content->custom_uris_back_forward_list.end();)
                    {
                        if(it->webkit_index >= wrapped_index)
                        {
                            it = content->custom_uris_back_forward_list.erase(it);
                            content->back_forward_list_len--;
                        }
                        else
                        {
                            ++it;
                        }
                    }
                }
            }
            else
            {
                orion::log_verbose("on_webview_back_forward_list_changed(): likely loaded uri at the end of back forward list without pruning");
            }
        }
        else
        {
            orion::log_debug("on_webview_back_forward_list_changed(): added new item but forward list exists");
            orion::log_debug("unexpected, likely will break tab state for id %ld", content->id.value);
        }
    }
    
    content->webview_current_back_forward_index = wrapped_index;
    if(content->next_load_finished_should_show_webview && !webkit_web_view_is_loading(content->content_webview))
    {
        orion_webview_tab_content_show_webview(content);
        content->next_load_finished_should_show_webview = false;
    }
    if(!content->is_on_custom_widget)
    {
        content->current_back_forward_index = wrapped_index;
    }
    content->back_forward_list_len = 1 + g_list_length(forward_list) + g_list_length(back_list) + content->custom_uris_back_forward_list.size();
    content->prev_webkit_forward_list_len = g_list_length(forward_list);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_BACK]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_FORWARD]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_BACK_LIST]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_FORWARD_LIST]);
}

#endif

//endregion



//region Getters, setters

//this is called when uri of existing tab is changed to another uri
//loads new uri in webview, maintains back forward list
void
orion_webview_tab_content_load_uri(OrionWebviewTabContent* content, orion::Uri uri)
{
    orion::log_verbose("orion_webview_tab_content_load_uri: uri=%s", uri.uri().c_str());
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(!uri.uri().length())
    {
        return;
    }

    content->suppress_next_history_entry = FALSE;
    content->showing_tls_error_page = FALSE;
    if (content->content_webview) {
        g_object_set_data(G_OBJECT(content->content_webview), "orion-tls-error-page-pending", NULL);
        orion_webkit_webview_clear_crashed_uri(ORION_WEBKIT_WEBVIEW(content->content_webview));
    }
    content->last_active_monotonic_us = boottime_us();

    bool widget_obtained = false;
    if(uri.known_scheme() == orion::Uri::Scheme::orion)
    {
        std::string title;
        GIcon* icon = NULL;
        GtkWidget* widget = NULL;
        widget_obtained = orion::custom_uri_get_corresponding_widget(uri.uri(), &widget, &title, &icon);
        if(widget_obtained)
        {
            const bool was_lazy_or_suspended = (content->is_lazy_unloaded || content->is_suspended);
            content->is_lazy_unloaded = FALSE;
            content->is_suspended = FALSE;
            if (was_lazy_or_suspended)
            {
                notify_suspended_state_changed(content);
            }
            orion_webview_tab_content_show_widget(content, widget);
            content->current_back_forward_index++;
            content->back_forward_list_len = content->current_back_forward_index;
            content->custom_uris_back_forward_list.push_back(orion::TabBackForwardListEntryDto{
                .tab_id = content->id,
                .webkit_index = content->current_back_forward_index,
                .uri = uri.uri()
            });

            orion_webview_tab_content_set_tab_title_internal(content, title.c_str());
            if(icon)
            {
                defer([&icon]{ g_clear_object(&icon); });
                orion_webview_tab_content_set_tab_favicon(content, icon);
            }
            
            for(auto entry_it = content->custom_uris_back_forward_list.begin(); entry_it != content->custom_uris_back_forward_list.end();)
            {
                if(entry_it->webkit_index > content->back_forward_list_len)
                {
                    entry_it = content->custom_uris_back_forward_list.erase(entry_it);
                }
                else
                {
                    ++entry_it;
                }
            }
        }
    }
    

    //failed to handle as custom uri, proceeding to load in webview
    if(!widget_obtained)
    {
        //if webview is not on the index directly before the current span of custom widgets, force it there
        if(content->is_on_custom_widget && content->content_webview) //means webview current index is desynced from actual current back forward index
        {
            int64_t i = content->current_back_forward_index;
            for(; i >= 1; i--)
            {
                auto it = std::find_if(
                    content->custom_uris_back_forward_list.cbegin(),
                    content->custom_uris_back_forward_list.cend(),
                    [i](const orion::TabBackForwardListEntryDto& a){ return a.webkit_index == i; }
                );
                
                if(it == content->custom_uris_back_forward_list.cend())
                {
                    break;
                }
            }

            //i is the target index we want webview to end up on, or 0 if there is no webview item preceeding the current span of custom uris
            if(i != content->webview_current_back_forward_index)
            {
                if(i > 0)
                {
                    GList* webkit_bf_list = g_list_reverse(get_webkit_fb_glist(content));
                    defer([webkit_bf_list]{ g_list_free(webkit_bf_list); });

                    int64_t target_webkit_bf_list_index = i - std::count_if( // index starting from 1
                        content->custom_uris_back_forward_list.cbegin(),
                        content->custom_uris_back_forward_list.cend(),
                        [i](const orion::TabBackForwardListEntryDto& a){ return a.webkit_index == i; }
                    );

                    if(!(1 <= target_webkit_bf_list_index && target_webkit_bf_list_index <= g_list_length(webkit_bf_list)))
                    {
                        orion::log_debug("orion_webview_tab_content_load_uri():");
                        orion::log_error("calculated invalid webkit bf list index to move webview to for loading uri");
                        return;
                    }
                    
                    WebKitBackForwardListItem* item = WEBKIT_BACK_FORWARD_LIST_ITEM(g_list_nth_data(webkit_bf_list, target_webkit_bf_list_index - 1));
                    
                    orion_webkit_webview_ignore_next_download(ORION_WEBKIT_WEBVIEW(content->content_webview));
                    webkit_web_view_go_to_back_forward_list_item(content->content_webview, item);
                }
                else
                {
                    g_signal_handlers_disconnect_by_data(content->content_webview, content);
                    orion::gtk::widget_unparent_wrapper(content->content_webview);
                    content->content_webview = NULL;
                    for(auto it = content->custom_uris_back_forward_list.begin(); it != content->custom_uris_back_forward_list.end();)
                    {
                        if(it->webkit_index > content->current_back_forward_index)
                        {
                            it = content->custom_uris_back_forward_list.erase(it);
                        }
                        else
                        {
                            ++it;
                        }
                    }
                }
            }
        }

        if(!content->content_webview)
        {
            const bool was_lazy_or_suspended = (content->is_lazy_unloaded || content->is_suspended);
            content->is_lazy_unloaded = FALSE;
            content->is_suspended = FALSE;
            if (was_lazy_or_suspended)
            {
                notify_suspended_state_changed(content);
            }
            content->dto.reset();
            content->uri = uri;

            MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(content));
            if (!win || content->webview_request_in_flight)
            {
                return;
            }
            content->already_initialized = TRUE;
            content->webview_request_in_flight = TRUE;
            if (!content->is_loading) {
                content->is_loading = TRUE;
                g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_LOADING]);
            }
            if (content->is_on_custom_widget && content->current_widget) {
                gtk_widget_add_css_class(content->current_widget, "orion-start-page-loading");
            }
            auto& factory = main_window_get_current_webview_factory(win);
            orion::gtk::WeakRefWrapper self_weak(content);

            factory.web_view_for_content([self_weak, uri](WebViewRef web_view){
                auto self_strong = self_weak.lock();
                if (!self_strong) return;
                OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
                self->webview_request_in_flight = FALSE;
                if (!web_view) {
                    if (self->is_loading) {
                        self->is_loading = FALSE;
                        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_LOADING]);
                    }
                    if (self->is_on_custom_widget && self->current_widget) {
                        gtk_widget_remove_css_class(self->current_widget, "orion-start-page-loading");
                    }
                    return;
                }
                WebKitWebView* content_webview = WEBKIT_WEB_VIEW(web_view.get());
                self->content_webview = content_webview;

                orion::log_verbose("orion_webview_tab_content_load_uri: loading uri: %s", uri.uri().c_str());
                self->back_forward_list_len = self->current_back_forward_index;
                orion_webview_tab_content_web_view_obtained(self, false);
                webkit_web_view_load_uri(WEBKIT_WEB_VIEW(self->content_webview), uri.uri().c_str());
                if(self->is_on_custom_widget)
                {
                    self->next_load_finished_should_show_webview = true;
                }
            });
        }
        else
        {
            const bool was_lazy_or_suspended = (content->is_lazy_unloaded || content->is_suspended);
            content->is_lazy_unloaded = FALSE;
            content->is_suspended = FALSE;
            content->web_process_terminated = FALSE;
            if (was_lazy_or_suspended)
            {
                notify_suspended_state_changed(content);
            }
            if (!content->is_loading) {
                content->is_loading = TRUE;
                g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_LOADING]);
            }
            if (content->is_on_custom_widget && content->current_widget) {
                gtk_widget_add_css_class(content->current_widget, "orion-start-page-loading");
            }
            webkit_web_view_load_uri(WEBKIT_WEB_VIEW(content->content_webview), uri.uri().c_str());
            if(content->is_on_custom_widget)
            {
                content->next_load_finished_should_show_webview = true;
            }
        }

        orion::log_verbose("orion_webview_tab_content_load_uri: loading uri: %s", uri.uri().c_str());
    }
#endif
}

orion::TabId
orion_webview_tab_content_get_id(OrionWebviewTabContent* content)
{
    return ORION_WEBVIEW_TAB_CONTENT(content)->id;
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
WebKitWebView*
orion_webview_tab_content_get_webview(OrionWebviewTabContent* content)
{
    return ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
}

// The view the user sees: the reader mode view while reader mode is on, otherwise the page view.
// Used for printing, where the original page would give a different document.
WebKitWebView*
orion_webview_tab_content_get_displayed_webview(OrionWebviewTabContent* content)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    if (self->reader_mode_is_shown && self->reader_mode_webview) return self->reader_mode_webview;
    return self->content_webview;
}

const std::unordered_set<std::string>&
orion_webview_tab_content_get_current_page_resource_domains(OrionWebviewTabContent* content)
{
    return ORION_WEBVIEW_TAB_CONTENT(content)->current_page_resource_domains;
}
#endif

void
orion_webview_tab_content_stop_loading(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    WebKitWebView* webview = self->content_webview;
    if (webview) {
        webkit_web_view_stop_loading(webview);
    }
    if (self->is_on_custom_widget && self->current_widget) {
        gtk_widget_remove_css_class(self->current_widget, "orion-start-page-loading");
    }
    if (self->is_loading && (!webview || !webkit_web_view_is_loading(webview))) {
        self->is_loading = FALSE;
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_LOADING]);
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

void
orion_webview_tab_content_reload_bypass_cache(OrionWebviewTabContent* content)
{
    orion_webview_tab_content_reload_internal(content, /*bypass_cache=*/true);
}

void
orion_webview_tab_content_find_search(OrionWebviewTabContent* content, const std::string& text,
    gboolean ignore_case, gboolean wrap_around, gboolean starts_with)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(content);
    if (webview) {
        WebKitFindController* find_controller = webkit_web_view_get_find_controller(webview);


        WebKitFindOptions options = WEBKIT_FIND_OPTIONS_NONE;
        if (ignore_case) options = static_cast<WebKitFindOptions>(options | WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE);
        if (wrap_around) {
            options = static_cast<WebKitFindOptions>(options | WEBKIT_FIND_OPTIONS_WRAP_AROUND);
            content->cpp_data.find_wrap_around = true;
        } else {
            options = static_cast<WebKitFindOptions>(options | WEBKIT_FIND_OPTIONS_WRAP_AROUND);
            content->cpp_data.find_wrap_around = false;
        }
        if (starts_with) options = static_cast<WebKitFindOptions>(options | WEBKIT_FIND_OPTIONS_AT_WORD_STARTS);

        auto diacritics_stripped_text = orion::str::strip_diacritics(text);
        webkit_find_controller_search(find_controller, diacritics_stripped_text.c_str(), options, G_MAXUINT);
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

void
orion_webview_tab_content_find_next(OrionWebviewTabContent* content)
{

    if (content->cpp_data.find_total_matches == 0) {
        return;
    }

    if (content->cpp_data.find_current_match_index >= content->cpp_data.find_total_matches - 1) {
        if (content->cpp_data.find_wrap_around) {
            content->cpp_data.find_current_match_index = 0;
        } else {
            return;
        }
    } else {
        content->cpp_data.find_current_match_index++;
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    if (WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(self)) {
        self->find_suppress_next_result_callback = TRUE;
        webkit_find_controller_search_next(webkit_web_view_get_find_controller(webview));
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

void
orion_webview_tab_content_find_previous(OrionWebviewTabContent* content)
{

    if (content->cpp_data.find_total_matches == 0) {
        return;
    }

    if (content->cpp_data.find_current_match_index == 0) {
        if (content->cpp_data.find_wrap_around) {
            content->cpp_data.find_current_match_index = content->cpp_data.find_total_matches - 1;
        } else {
            return;
        }
    } else {
        content->cpp_data.find_current_match_index--;
    }


#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    if (WebKitWebView* webview = orion_webview_tab_content_get_displayed_webview(self)) {
        self->find_suppress_next_result_callback = TRUE;
        webkit_find_controller_search_previous(webkit_web_view_get_find_controller(webview));
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

void
orion_webview_tab_content_find_finish(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(content);
    WebKitWebView* displayed = orion_webview_tab_content_get_displayed_webview(self);
    if (displayed) {
        webkit_find_controller_search_finish(webkit_web_view_get_find_controller(displayed));
    }
    if (self->content_webview && self->content_webview != displayed) {
        webkit_find_controller_search_finish(webkit_web_view_get_find_controller(self->content_webview));
    }
    if (self->reader_mode_webview && self->reader_mode_webview != displayed) {
        webkit_find_controller_search_finish(webkit_web_view_get_find_controller(self->reader_mode_webview));
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

void
orion_webview_tab_content_set_find_result_callback(OrionWebviewTabContent* content, std::function<void(guint, gboolean)> callback)
{

    auto callback_wrapper = [callback,content](guint count, gboolean finished) {

    content->cpp_data.find_total_matches = finished ? count : 0;
    content->cpp_data.find_current_match_index = finished ? 0 : count;
            
    callback(count, finished);
    };

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    ORION_WEBVIEW_TAB_CONTENT(content)->find_result_callback = callback_wrapper;
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

gboolean
orion_webview_tab_content_is_on_custom_widget(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), FALSE);
    return content->is_on_custom_widget;
}

void
orion_webview_tab_content_set_zoom(OrionWebviewTabContent* content, orion::settings::PageZoom zoom)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (!webview) return;
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    if (!win) return;
    int64_t zoom_percent = page_zoom_to_zoom_percent(zoom);
    orion::log_verbose("orion_webview_tab_content_set_zoom: zoom_percent=%d tab_id=%lld webview=%p",
        static_cast<int>(zoom_percent), content->id.value, webview
    );
    webkit_web_view_set_zoom_level(webview, zoom_percent / 100.0);
    
    if (orion_webview_tab_content_get_id(content) == main_window_get_current_tab_id(win)) {
        int64_t effective_pct = zoom_percent;
#if WEBKIT_CHECK_VERSION(2, 54, 0)
        if (!content->is_on_custom_widget) {
            if (WebKitWebView* displayed = orion_webview_tab_content_get_displayed_webview(content)) {
                effective_pct = std::llround(zoom_percent * webkit_web_view_get_magnification(displayed));
            }
        }
#endif
        main_window_update_page_zoom_button(win, effective_pct);
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

orion::Uri
orion_webview_tab_content_get_uri(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(content->is_on_custom_widget)
    {
        auto it = std::find_if(
            content->custom_uris_back_forward_list.cbegin(),
            content->custom_uris_back_forward_list.cend(),
            [index = content->current_back_forward_index](orion::TabBackForwardListEntryDto entry){
                return entry.webkit_index == index;
            });
        if(it == content->custom_uris_back_forward_list.cend())
        {
            return orion::Uri::parse_strict("");
        }

        return orion::Uri::parse_strict(it->uri.c_str());
    }
    else
    {
        if (content->content_webview != nullptr)
        {
            const char* uri = webkit_web_view_get_uri(content->content_webview);
            if (uri && uri[0] != '\0')
            {
                return orion::Uri::parse_strict(uri);
            }
            if (WebKitBackForwardList* list = webkit_web_view_get_back_forward_list(content->content_webview))
            {
                if (WebKitBackForwardListItem* item = webkit_back_forward_list_get_current_item(list))
                {
                    const char* item_uri = webkit_back_forward_list_item_get_uri(item);
                    if (item_uri && item_uri[0] != '\0')
                    {
                        return orion::Uri::parse_strict(item_uri);
                    }
                }
            }
        }
        else
        {
            orion::log_verbose("orion_webview_tab_content_get_uri: content_webview is null");
        }
        if (content->dto && !content->dto->uri.empty())
        {
            return orion::Uri::parse_strict(content->dto->uri.c_str());
        }
        if (content->uri && !content->uri->uri().empty())
        {
            return content->uri.value();
        }
        return orion::Uri::parse_strict("");
    }
#else
    return orion::Uri::parse_strict("");
#endif
}

static std::string
orion_webview_tab_content_get_title_internal(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    // if(content->is_on_custom_widget)
    // {
    //     auto it = std::find_if(content->custom_uris_back_forward_list.cbegin(), content->custom_uris_back_forward_list.cend(),
    //         [index = content->current_back_forward_index](orion::TabBackForwardListEntryDto entry){return entry.webkit_index == index;});
    //     if(it == content->custom_uris_back_forward_list.cend())
    //     {
    //         return "";
    //     }

    //     return orion::custom_uri_get_corresponding_title(it->uri);
    // }
    // else
    // {
    //     if(content->content_webview)
    //     {
    //         const char* title = webkit_web_view_get_title(content->content_webview);
    //         return title?title:"";
    //     }
    //     else
    //     {
    //         orion::log_debug("orion_webview_tab_content_get_title_internal(): content->is_on_custom_widget == false but webview not constructed yet");
    //         return "";
    //     }
    // }
    return content->title;
#else
    return "Example";
#endif
}

std::string
orion_webview_tab_content_get_title(OrionWebviewTabContent* content)
{
    std::string title = orion_webview_tab_content_get_title_internal(content);
    orion::log_verbose("orion_webview_tab_content_get_title: tab_id=%lld title=%s",
        content->id.value, title.c_str()
    );
    return title;
}

//returns a strong reference to the icon or NULL if fail
GIcon*
orion_webview_tab_content_get_icon(OrionWebviewTabContent* content)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTENT(content), NULL);


    if (content->is_suspended && !content->is_on_custom_widget) {
        //TODO: FIXME: check memory handling with orion::gtk::convert_icon_to_texture
        GdkTexture* original_texture = content->icon
            ? orion::gtk::convert_icon_to_texture(content->icon, 64)
            : NULL;
        if(original_texture)
        {
            defer([original_texture]{ g_object_unref(original_texture); });
            GdkTexture* modified_favicon = orion::gtk::create_transparent_grayscale_favicon(
                original_texture, orion::gtk::SUSPENDED_FAVICON_ALPHA);
            return G_ICON(modified_favicon);
        }
        else if (content->icon)
        {
            return g_object_ref(content->icon);
        }
        else if (!content->is_on_custom_widget)
        {
            return g_object_ref(get_default_web_favicon());
        }
        else
        {
            return NULL;
        }
    } 
    else 
    {
        if(content->icon)
        {
            return g_object_ref(content->icon);
        }
        else if (!content->is_on_custom_widget)
        {
            return g_object_ref(get_default_web_favicon());
        }
        else
        {
            return NULL;
        }
    }
}

bool
orion_webview_tab_content_get_is_loading(OrionWebviewTabContent* content)
{
    return ORION_WEBVIEW_TAB_CONTENT(content)->is_loading;
}

gboolean
orion_webview_tab_content_get_is_playing_audio(OrionWebviewTabContent* content)
{
    return ORION_WEBVIEW_TAB_CONTENT(content)->is_playing_audio;
}

gboolean
orion_webview_tab_content_get_is_muted(OrionWebviewTabContent* content)
{
    return ORION_WEBVIEW_TAB_CONTENT(content)->is_muted;
}

void
orion_webview_tab_content_set_is_muted(OrionWebviewTabContent* content, gboolean muted)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* webview = ORION_WEBVIEW_TAB_CONTENT(content)->content_webview;
    if (webview) {
        webkit_web_view_set_is_muted(webview, muted);
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

orion::TlsStatus
orion_webview_tab_content_get_tls_status(OrionWebviewTabContent* content)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(content->is_on_custom_widget)
    {
        return orion::TlsStatus::local;
    }
    else
    {
        if(content->content_webview)
        {
            gint64 val = gint64(orion::TlsStatus::none);
            g_object_get(content->content_webview, "tls-status", &val, NULL);
            return orion::TlsStatus(val);
        }
        else
        {
            return orion::TlsStatus::none;
        }
    }
#else
    return orion::TlsStatus::none;
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

//endregion



//region Constructor, init and context menu
[[maybe_unused]]
static void
orion_webview_tab_content_apply_dto(OrionWebviewTabContent* content, orion::TabDto& dto)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    const unsigned long len = dto.session_state.size();
    bool loaded_custom_widget = false;

    if (len)
    {
        // Only suppress noisy intermediate signals during session-state deserialization;
        // unblock BEFORE initiating the page load so WEBKIT_LOAD_STARTED, notify::is-loading,
        // notify::uri, and content-blocker/ITP/JS sync all run normally.
        g_signal_handlers_block_matched(content->content_webview, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, content);

        GBytes* buf = g_bytes_new(dto.session_state.data(), len);
        WebKitWebViewSessionState* state = webkit_web_view_session_state_new(buf);
        g_bytes_unref(buf);

        if (state)
        {
            webkit_web_view_restore_session_state(content->content_webview, state);
            webkit_web_view_session_state_unref(state);
        }

        WebKitBackForwardList* list = webkit_web_view_get_back_forward_list(content->content_webview);
        content->back_forward_list_len =
            (list ? webkit_back_forward_list_get_length(list) : 0) + content->custom_uris_back_forward_list.size();
        if (list)
        {
            GList_autoptr forward_list = webkit_back_forward_list_get_forward_list(list);
            content->prev_webkit_forward_list_len = g_list_length(forward_list);
        }

        g_signal_handlers_unblock_matched(content->content_webview, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, content);

        auto it = std::find_if(
            content->custom_uris_back_forward_list.cbegin(),
            content->custom_uris_back_forward_list.cend(),
            [index = content->current_back_forward_index](const orion::TabBackForwardListEntryDto& entry){
                return entry.webkit_index == index;
            });

        if (it != content->custom_uris_back_forward_list.cend())
        {
            orion::Uri uri = orion::Uri::parse_strict(it->uri.c_str());
            std::string title;
            GtkWidget* widget = NULL;
            GIcon* icon = NULL;
            if (orion::custom_uri_get_corresponding_widget(uri.uri(), &widget, &title, &icon))
            {
                loaded_custom_widget = true;
                content->suppress_next_history_entry = FALSE;
                orion_webview_tab_content_show_widget(content, widget);
                orion_webview_tab_content_set_tab_title_internal(content, title.c_str());
                if (icon)
                {
                    defer([&icon]{ g_clear_object(&icon); });
                    orion_webview_tab_content_set_tab_favicon(content, icon);
                }
            }
        }

        if (!loaded_custom_widget)
        {
            content->is_on_custom_widget = false;
            g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_READERABLE]);
            gtk_widget_set_visible(GTK_WIDGET(content->content_webview), true);
            gtk_widget_queue_resize(GTK_WIDGET(content));

            // Do not load the page if the tab is suspended.
            if (!content->is_suspended)
            {
                orion_webview_tab_content_restore_or_load_current_page(
                    content, /*bypass_cache=*/false, /*was_terminated=*/false, /*is_user_reload=*/false);
            }
        }
    }
    else if (dto.uri.size())
    {
        orion::Uri uri = orion::Uri::parse_strict(dto.uri.c_str());
        bool flag = true;
        if (uri.known_scheme() == orion::Uri::Scheme::orion)
        {
            std::string title;
            GtkWidget* widget = NULL;
            GIcon* icon = NULL;
            if (orion::custom_uri_get_corresponding_widget(uri.uri(), &widget, &title, &icon))
            {
                webkit_web_view_stop_loading(content->content_webview);

                content->is_on_custom_widget = true;
                loaded_custom_widget = true;
                content->suppress_next_history_entry = FALSE;
                g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_READERABLE]);
                content->current_back_forward_index = 1;
                content->back_forward_list_len = content->current_back_forward_index;
                content->custom_uris_back_forward_list.push_back(orion::TabBackForwardListEntryDto{
                    .tab_id = content->id,
                    .webkit_index = content->current_back_forward_index,
                    .uri = uri.uri()
                });
                flag = false;

                orion_webview_tab_content_show_widget(content, widget);
                orion_webview_tab_content_set_tab_title_internal(content, title.c_str());
                if (icon)
                {
                    defer([&icon]{ g_clear_object(&icon); });
                    orion_webview_tab_content_set_tab_favicon(content, icon);
                }
            }
        }
        if (flag)
        {
            if (content->webview_current_back_forward_index == content->current_back_forward_index + 1)
            {
                orion_webkit_webview_ignore_next_download(ORION_WEBKIT_WEBVIEW(content->content_webview));
                webkit_web_view_go_back(content->content_webview);
            }
            orion::log_verbose("orion_webview_tab_content_apply_dto(): loading uri: %s", uri.uri().c_str());
            content->is_on_custom_widget = false;
            g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_READERABLE]);
            gtk_widget_set_visible(GTK_WIDGET(content->content_webview), true);
            gtk_widget_queue_resize(GTK_WIDGET(content));
            if (!content->is_suspended)
            {
                webkit_web_view_load_uri(WEBKIT_WEB_VIEW(content->content_webview), uri.uri().c_str());
            }
        }
    }

    content->is_loading = webkit_web_view_is_loading(content->content_webview);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_IS_LOADING]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_BACK]);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_CAN_GO_FORWARD]);
    // Do not call save_state() prematurely for web pages here: show_widget() already saves custom
    // widget state, and on_webview_load_changed(WEBKIT_LOAD_FINISHED) saves web page state once loaded.
    orion_webview_tab_content_on_uri_initialized_or_changed(content);
#else
    (void)content;
    (void)dto;
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static void
orion_webview_tab_content_web_view_constructed(OrionWebviewTabContent* content)
{
    if(content->uri) {
        auto& uri = content->uri.value();
        if(strlen(uri.uri().c_str())) orion_webview_tab_content_load_uri(content, uri);
    }

    if(content->dto) {
        content->is_initial_load = true;
        auto& dto = content->dto.value();
        orion_webview_tab_content_apply_dto(content, dto);
    }
}
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

OrionWebviewTabContent*
orion_webview_tab_content_new_from_dto_lazy(
    orion::TabDto dto, std::vector<orion::TabBackForwardListEntryDto> back_forward_list, bool lazy_restore)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(g_object_new(ORION_WEBVIEW_TAB_CONTENT_TYPE, NULL));
    content->is_suspended = dto.is_suspended ? TRUE : FALSE;
    content->is_lazy_unloaded = (lazy_restore || dto.is_suspended) ? TRUE : FALSE;
    content->suppress_next_history_entry = (lazy_restore || !dto.session_state.empty()) ? TRUE : FALSE;
    content->last_active_monotonic_us = boottime_us();

    std::string initial_title = dto.name;
    if (initial_title.empty() && !dto.uri.empty())
    {
        orion::Uri parsed = orion::Uri::parse_strict(dto.uri.c_str());
        if (parsed.known_scheme() == orion::Uri::Scheme::orion)
        {
            initial_title = orion::custom_uri_get_corresponding_title(dto.uri);
        }
        else if (!parsed.authority().empty())
        {
            initial_title = parsed.authority();
        }
        else
        {
            initial_title = dto.uri;
        }
    }

    content->back_forward_list_len = dto.merged_back_forward_list_length;
    content->current_back_forward_index = dto.back_forward_list_index;
    content->webview_current_back_forward_index = dto.webkit_back_forward_list_index;
    content->id = dto.id;
    content->dto.emplace(std::move(dto));
    content->custom_uris_back_forward_list = std::move(back_forward_list);
    orion_webview_tab_content_set_tab_title_internal(content, initial_title.c_str());

    return content;
}

OrionWebviewTabContent*
orion_webview_tab_content_new_from_dto(
    orion::TabDto dto, std::vector<orion::TabBackForwardListEntryDto> back_forward_list)
{
    return orion_webview_tab_content_new_from_dto_lazy(
        std::move(dto), std::move(back_forward_list), /*lazy_restore=*/false);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static void
on_webview_process_terminated(WebKitWebView* /*webview*/, WebKitWebProcessTerminationReason /*reason*/, gpointer user_data)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(user_data);
    if (!content) return;
    content->web_process_terminated = TRUE;
    content->has_committed_load = FALSE;
}

static void
orion_webview_tab_content_web_view_obtained(OrionWebviewTabContent* self, bool run_constructed)
{
    gtk_widget_set_parent(GTK_WIDGET(self->content_webview), GTK_WIDGET(self));
    orion_webkit_webview_set_page_tweaks_enabled(ORION_WEBKIT_WEBVIEW(self->content_webview), TRUE);

    g_signal_connect_object(
        self->content_webview, "web-process-terminated", G_CALLBACK(on_webview_process_terminated), self, G_CONNECT_DEFAULT
    );

    g_signal_connect_object(
        self->content_webview, "notify::uri", G_CALLBACK(on_webview_uri_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::title", G_CALLBACK(on_webview_title_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::favicon", G_CALLBACK(on_webview_favicon_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-loading", G_CALLBACK(on_webview_is_loading_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-playing-audio", G_CALLBACK(on_webview_is_playing_audio_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-muted", G_CALLBACK(on_webview_is_muted_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-capturing-camera", G_CALLBACK(on_webview_media_capture_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-capturing-microphone", G_CALLBACK(on_webview_media_capture_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-capturing-display", G_CALLBACK(on_webview_media_capture_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::is-capturing-media", G_CALLBACK(on_webview_media_capture_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "notify::tls-status", G_CALLBACK(notify_tls_status), self, G_CONNECT_SWAPPED
    );
    g_signal_connect_object(
        self->content_webview, "load-changed", G_CALLBACK (on_webview_load_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        self->content_webview, "resource-load-started",
        G_CALLBACK(on_webview_resource_load_started), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        webkit_web_view_get_back_forward_list(self->content_webview), "changed",
        G_CALLBACK(on_webview_back_forward_list_changed), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        webkit_web_view_get_find_controller(self->content_webview), "found-text",
        G_CALLBACK(on_find_controller_found_text), self, G_CONNECT_DEFAULT
    );
    g_signal_connect_object(
        webkit_web_view_get_find_controller(self->content_webview), "failed-to-find-text",
        G_CALLBACK(on_find_controller_failed_to_find_text), self, G_CONNECT_DEFAULT
    );

    //TODO: implement these
    //g_signal_connect(content_webview, "mouse-target-changed", G_CALLBACK(on_webview_mouse_target_changed), self);
    //TODO: use context-menu signal to modify the back 


    register_autofill_input_focus_handler(self);
    register_form_submit_handler(self);
    register_console_redirect_handler(self); // not used at the moment
    register_reader_data_handler(self);
    register_reader_epoch_handler(self);
    register_element_picker_handler(self);
    register_web_inspector_handler(self);
    
    // This is a solution that is similar to Mac Orion, but it is not ideal. It exposes CertificateWarningHandler
    // to all untrusted pages and that can be abused. We could rework this in the future by using Firefox approach
    // that shows certificate chain info in a separate tab page using special URL scheme, and that does not require
    // any native dialog when the user wants to add an exception. So basically using a custom (security) origin
    // is a better approach (but we still want to avoid changing the URL in address entry in this case and we
    // want to avoid back/forward list modification). This declarative approach is probably ideal.
    // Another possible approach is to make the handler registration/deregistration dynamic, so that it is registered
    // only when out error page is loaded and deregistered when the user navigates away from it. But that can still
    // expose the handler to untrusted pages.
    register_certificate_warning_handler(self);

    WebKitUserContentManager* ucm = webkit_web_view_get_user_content_manager(self->content_webview);
    static WebKitUserScript* const kAutofillScript = []() -> WebKitUserScript* {
        const std::string src = orion::gtk::get_autofill_script();
        return webkit_user_script_new_for_world(
            src.c_str(),
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            AUTOFILL_WORLD,
            NULL,
            NULL
        );
    }();
    static WebKitUserScript* const kInputFocusScript = []() -> WebKitUserScript* {
        const std::string src = orion::gtk::get_input_focus_script();
        return webkit_user_script_new_for_world(
            src.c_str(),
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            AUTOFILL_WORLD,
            NULL,
            NULL
        );
    }();
    static WebKitUserScript* const kFormSubmitScript = []() -> WebKitUserScript* {
        const std::string src = orion::gtk::get_form_submit_script();
        return webkit_user_script_new_for_world(
            src.c_str(),
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            AUTOFILL_WORLD,
            NULL,
            NULL
        );
    }();
    static WebKitUserScript* const kReaderEpochScript = []() -> WebKitUserScript* {
        const std::string src = orion::gtk::get_reader_epoch_script("readerEpoch");
        return webkit_user_script_new_for_world(
            src.c_str(),
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            READABILITY_SCRIPT_WORLD,
            NULL,
            NULL
        );
    }();
    webkit_user_content_manager_add_script(ucm, kAutofillScript);
    webkit_user_content_manager_add_script(ucm, kInputFocusScript);
    webkit_user_content_manager_add_script(ucm, kFormSubmitScript);
    webkit_user_content_manager_add_script(ucm, kReaderEpochScript);
    orion_webview_tab_view_reschedule_idle_sweep();

    g_object_bind_property(self, "can-go-back", self->content_webview, "can-go-back", G_BINDING_SYNC_CREATE);
    g_object_bind_property(self, "can-go-forward", self->content_webview, "can-go-forward", G_BINDING_SYNC_CREATE);

    g_signal_connect_data(self->content_webview, "go-back", G_CALLBACK(orion_webview_tab_content_go_back), self, NULL, G_CONNECT_SWAPPED);
    g_signal_connect_data(self->content_webview, "go-forward", G_CALLBACK(orion_webview_tab_content_go_forward), self, NULL, G_CONNECT_SWAPPED);
    
    if(run_constructed)
    {
        orion_webview_tab_content_web_view_constructed(self);
    }

    if (self->pending_reload)
    {
        const bool bypass = self->pending_reload_bypass_cache;
        self->pending_reload = FALSE;
        self->pending_reload_bypass_cache = FALSE;
        if (!webkit_web_view_is_loading(self->content_webview) || bypass)
        {
            orion_webview_tab_content_reload_internal(self, bypass);
        }
    }

    self->is_loading = webkit_web_view_is_loading(self->content_webview);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_LOADING]);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_CAN_GO_BACK]);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_CAN_GO_FORWARD]);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_URI]);

    self->is_playing_audio = webkit_web_view_is_playing_audio(self->content_webview);
    self->is_muted = webkit_web_view_get_is_muted(self->content_webview);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_PLAYING_AUDIO]);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_IS_MUTED]);
    if (self->is_playing_audio)
    {
        dew_mpris_on_webview_audio_changed(G_OBJECT(self->content_webview));
    }
    on_webview_media_capture_changed(self->content_webview, nullptr, self);
    notify_tls_status(self);
}
#endif

void
orion_webview_tab_content_add_blocked_popup(OrionWebviewTabContent* content, const std::string& url)
{
    content->blocked_popup_urls.push_back(url);
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_BLOCKED_POPUPS_COUNT]);
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(content)));
    if (win && orion_webview_tab_content_get_id(content) == main_window_get_current_tab_id(win))
        main_window_update_popup_blocked_button(win, (guint)content->blocked_popup_urls.size());
}

const std::vector<std::string>&
orion_webview_tab_content_get_blocked_popup_urls(OrionWebviewTabContent* content)
{
    return content->blocked_popup_urls;
}

void
orion_webview_tab_content_clear_blocked_popups(OrionWebviewTabContent* content)
{
    if (content->blocked_popup_urls.empty()) return;
    content->blocked_popup_urls.clear();
    g_object_notify_by_pspec(G_OBJECT(content), obj_properties[PROP_BLOCKED_POPUPS_COUNT]);
}

void
orion_webview_tab_content_set_edit_text_on_page(OrionWebviewTabContent* self, bool edit_text_on_page)
{
    self->edit_text_on_page = edit_text_on_page;
    orion::log_debug("inject edit-text-on-page script: tab=%lld enable=%d", self->id.value, edit_text_on_page);
    evaluate_edit_text_on_page_script(self, edit_text_on_page);
}

bool
orion_webview_tab_content_get_edit_text_on_page(OrionWebviewTabContent* self)
{
    return self->edit_text_on_page;
}

void
orion_webview_tab_content_force_allow_copy_and_paste(OrionWebviewTabContent* self)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    orion_webview_tab_content_evaluate_javascript(
        self,
        orion::scripts::get_allow_copy_and_paste_script().c_str(),
        -1,
        NULL, // world_name - will not work if custom name is used
        NULL, // source_uri
        NULL, // cancellable
        NULL, // callback
        NULL  // data
    );
#endif
}

void
orion_webview_tab_content_start_element_picker(OrionWebviewTabContent* self)
{
    //NOTE: race conditions hopefully avoided, as the element picker element destroys itself upon any events signalling navigation/hiding of that page
    //meaning even if end runs against a newer document than we want, we should be fine
    //there is also only a single EraseElementsBar, meaning that we should never produce a second start_element_picker call before the previous
    //operation's end_element_picker, and the ipc read in a single webprocess is synchronous, 
    //meaning the attempted end of a previous operation should happen prior to a new start,
    //plus we keep track of element picker running state using a local variable here anyway 
    if(self->element_picker_running) return;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    std::string& script = orion_app_get_script_string(orion::ScriptType::element_picker);
    orion_webview_tab_content_evaluate_javascript(
        self,
        script.c_str(),
        script.length(),
        PAGE_TWEAKS_SCRIPT_WORLD,
        NULL,
        NULL,
        NULL,
        NULL
    );
#endif
    self->element_picker_running = true;
}

void
orion_webview_tab_content_end_element_picker(OrionWebviewTabContent* self)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    const std::string script = R"(
        if(window.__orion_element_picker) {
            window.__orion_element_picker.remove();
            delete window.__orion_element_picker;
        }
    )";
    orion_webview_tab_content_evaluate_javascript(
        self,
        script.c_str(),
        script.length(),
        PAGE_TWEAKS_SCRIPT_WORLD,
        NULL,
        NULL,
        NULL,
        NULL
    );
#endif
}

void
orion_webview_tab_content_set_element_picker_already_erased_selectors(OrionWebviewTabContent* self, std::string_view selectors)
{
    if(!self->element_picker_running)
    {
        orion::log_error("orion_webview_tab_content_set_element_picker_already_erased_selectors(): no element picker is active currently");
        return;
    }

}

void
orion_webview_tab_content_set_preview_erased(OrionWebviewTabContent* self, std::string_view selectors, std::string_view host, gboolean value)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(!self->element_picker_running && value)
    {
        return;
    }
    if(self->content_webview)
    {
        orion_webkit_webview_set_preview_erased(ORION_WEBKIT_WEBVIEW(self->content_webview), selectors, host, value);
    }
#endif
}

void
orion_webview_tab_content_update_preview_erased_selectors(OrionWebviewTabContent* self, std::string_view selectors)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(!self->element_picker_running)
    {
        return;
    }
    if(self->content_webview)
    {
        orion_webkit_webview_update_preview_erased_selectors(ORION_WEBKIT_WEBVIEW(self->content_webview), selectors);
    }
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
OrionWebviewTabContent*
orion_webview_tab_content_new_from_webview(orion::TabId tab_id, OrionWebkitWebview* source)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(g_object_new(ORION_WEBVIEW_TAB_CONTENT_TYPE, NULL));
    content->id = tab_id;
    content->already_initialized = true;
    content->content_webview = WEBKIT_WEB_VIEW(source);

    WebKitBackForwardList* bf_list = webkit_web_view_get_back_forward_list(content->content_webview);
    GList* back_list = webkit_back_forward_list_get_back_list(bf_list);
    uint current_back_forward_index = g_list_length(back_list);
    g_list_free(back_list);

    content->back_forward_list_len = webkit_back_forward_list_get_length(bf_list);
    content->current_back_forward_index = current_back_forward_index + 1; //index starts from 1
    content->webview_current_back_forward_index = content->current_back_forward_index;
    
    orion_webview_tab_content_web_view_obtained(content);
    orion_webview_tab_content_show_webview(content);
    orion_webview_tab_content_save_state(content);
    return content;
}
#endif

static void
orion_webview_tab_content_dispose(GObject* gobject)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(gobject);
    orion_webview_tab_content_flush_pending_persistence(content);
    G_OBJECT_CLASS(orion_webview_tab_content_parent_class)->dispose(gobject);
    if(content->icon)
    {
        g_clear_object(&content->icon);
    }
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    clear_outgoing_custom_widget(content);
#endif
    g_clear_pointer(&content->current_widget, orion::gtk::widget_unparent_wrapper);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    dismiss_autofill_popover(content, /*immediate_unparent=*/true);
    const bool had_webview = (content->content_webview != nullptr || content->reader_mode_webview != nullptr);
    g_clear_pointer(&content->content_webview, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&content->reader_mode_webview, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&content->reader_template_script_watch, gtk_expression_watch_unwatch);
    if (had_webview)
    {
        maybe_trim_heap();
    }
#endif
    g_clear_pointer(&content->reader_font_size_index_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&content->reader_font_name_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&content->reader_text_alignment_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&content->reader_background_type_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&content->reader_border_shadow_enabled_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&content->reader_document_width_watch, gtk_expression_watch_unwatch);
}

static void
orion_webview_tab_content_finalize(GObject* gobject)
{
    orion::log_verbose("orion_webview_tab_content_finalize");

    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(gobject);

    global_core_api->single_setting_change().clear_observer(&self->show_favicons_inside_tabs_observer);
    global_core_api->single_setting_change().clear_observer(&self->always_show_website_titles_in_tabs_observer);
    global_core_api->settings_change().clear_observer(&self->settings_observer);


#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    g_clear_pointer(&self->prev_reader_init_script, webkit_user_script_unref);
    g_clear_pointer(&self->prev_reader_template_script, webkit_user_script_unref);
    std::destroy_at(&self->current_page_resource_domains);
    std::destroy_at(&self->current_page_seen_resource_hosts);
#endif

    std::destroy_at(&self->id);
    std::destroy_at(&self->dto);
    std::destroy_at(&self->uri);
    std::destroy_at(&self->custom_uris_back_forward_list);
    std::destroy_at(&self->show_favicons_inside_tabs_observer);
    std::destroy_at(&self->always_show_website_titles_in_tabs_observer);
    std::destroy_at(&self->title);
    std::destroy_at(&self->login_url);
    std::destroy_at(&self->blocked_popup_urls);
    std::destroy_at(&self->settings_observer);

    std::destroy_at(&self->cpp_data);

    G_OBJECT_CLASS(orion_webview_tab_content_parent_class)->finalize(gobject);
}

static void
orion_webview_tab_content_set_property(GObject* object, guint property_id, const GValue* value, GParamSpec* pspec)
{
    orion::log_verbose("orion_webview_tab_content_set_property: property_id=%u", property_id);
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(object);

    switch (property_id)
    {
        case PROP_URI:
            orion_webview_tab_content_load_uri(self, orion::Uri::parse_user_input(g_value_get_string(value)));
            break;
        case PROP_IS_READERABLE:
            self->is_readerable = g_value_get_boolean(value);
            g_object_notify_by_pspec(object, pspec);
            break;
        case PROP_IS_MUTED:
            orion_webview_tab_content_set_is_muted(self, g_value_get_boolean(value));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
            break;
    }
}

static void
orion_webview_tab_content_get_property(GObject* object, guint property_id, GValue* value, GParamSpec* pspec)
{
    orion::log_verbose("orion_webview_tab_content_get_property: property_id=%u", property_id);
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(object);

    switch (property_id)
    {
        case PROP_ID:
            g_value_set_int64(value, orion_webview_tab_content_get_id(self).value);
            break;
        case PROP_TAB_TITLE:
            g_value_set_string(value, orion_webview_tab_content_get_title(self).c_str());
            break;
        case PROP_ICON:
            g_value_take_object(value, orion_webview_tab_content_get_icon(self));
            break;
        case PROP_IS_LOADING:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_loading(self));
            break;
        case PROP_IS_SUSPENDED:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_suspended(self));
            break;
        case PROP_URI:
            g_value_set_string(value, orion_webview_tab_content_get_uri(self).uri().c_str());
            break;
        case PROP_CAN_GO_BACK:
            g_value_set_boolean(value, orion_webview_tab_content_can_go_back(self));
            break;
        case PROP_CAN_GO_FORWARD:
            g_value_set_boolean(value, orion_webview_tab_content_can_go_forward(self));
            break;
        case PROP_BLOCKED_POPUPS_COUNT:
            g_value_set_uint(value, (guint)self->blocked_popup_urls.size());
            break;
        case PROP_IS_READERABLE:
            g_value_set_boolean(value, self->is_on_custom_widget?false:self->is_readerable);
            break;
        case PROP_READER_MODE_ENABLED:
            g_value_set_boolean(value, self->reader_mode_enabled);
            break;
        case PROP_IS_PLAYING_AUDIO:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_playing_audio(self));
            break;
        case PROP_IS_MUTED:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_muted(self));
            break;
        case PROP_IS_CAPTURING_CAMERA:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_capturing_camera(self));
            break;
        case PROP_IS_CAPTURING_MICROPHONE:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_capturing_microphone(self));
            break;
        case PROP_IS_CAPTURING_DISPLAY:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_capturing_display(self));
            break;
        case PROP_IS_CAPTURING_MEDIA:
            g_value_set_boolean(value, orion_webview_tab_content_get_is_capturing_media(self));
            break;
        case PROP_TLS_STATUS:
            g_value_set_int64(value, gint64(orion_webview_tab_content_get_tls_status(self)));
            break;
        case PROP_BACK_LIST:
            g_value_take_boxed(value, orion_webview_tab_content_get_back_list(self));
            break;
        case PROP_FORWARD_LIST:
            g_value_take_boxed(value, orion_webview_tab_content_get_forward_list(self));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
            break;
    }
}




static void
orion_webview_tab_content_unmap(GtkWidget* widget)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(widget);
    if(self->element_picker_running)
    {
        orion_webview_tab_content_end_element_picker(self);
    }
    g_signal_emit(widget, obj_signals[SIG_ELEMENT_PICKER_FAIL], 0);
    GTK_WIDGET_CLASS(orion_webview_tab_content_parent_class)->unmap(widget);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static void
on_lazy_tab_cached_favicon_ready(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    auto* self_weak = static_cast<orion::gtk::WeakRefWrapper*>(user_data);
    defer([self_weak]{ delete self_weak; });

    GError* error = nullptr;
    GdkTexture* texture = webkit_favicon_database_get_favicon_finish(
        WEBKIT_FAVICON_DATABASE(source_object), res, &error);
    if (error)
    {
        g_error_free(error);
        return;
    }
    if (!texture)
    {
        return;
    }
    defer([texture]{ g_object_unref(texture); });

    auto self_strong = self_weak->lock();
    if (!self_strong) return;
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
    if (!self->is_on_custom_widget && !self->content_webview)
    {
        orion_webview_tab_content_set_tab_favicon(self, G_ICON(texture));
    }
}

static void
orion_webview_tab_content_fetch_cached_favicon_for_lazy_tab(OrionWebviewTabContent* self)
{
    if (!self || self->icon || self->content_webview) return;
    const orion::Uri uri = orion_webview_tab_content_get_uri(self);
    if (uri.uri().empty() || uri.known_scheme() == orion::Uri::Scheme::orion)
    {
        return;
    }
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return;

    WebExtensionWebViewFactory& factory = main_window_get_current_webview_factory(win);
    auto* network_session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
    if (!network_session) return;
    WebKitWebsiteDataManager* data_manager = webkit_network_session_get_website_data_manager(network_session);
    if (!data_manager) return;
    WebKitFaviconDatabase* favicon_db = webkit_website_data_manager_get_favicon_database(data_manager);
    if (!favicon_db) return;

    auto* self_weak = new orion::gtk::WeakRefWrapper(self);
    webkit_favicon_database_get_favicon(
        favicon_db,
        uri.uri().c_str(),
        nullptr,
        on_lazy_tab_cached_favicon_ready,
        self_weak);
}

static void
orion_webview_tab_content_request_webview(OrionWebviewTabContent* self)
{
    if (!self || self->content_webview || self->webview_request_in_flight) return;
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) return;

    self->already_initialized = TRUE;
    self->webview_request_in_flight = TRUE;

    WebExtensionWebViewFactory& factory = main_window_get_current_webview_factory(win);
    orion::gtk::WeakRefWrapper self_weak(self);
    factory.web_view_for_content([self_weak](WebViewRef web_view){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
        self->webview_request_in_flight = FALSE;
        if (!web_view) return;

        WebKitWebView* content_webview = WEBKIT_WEB_VIEW(web_view.get());
        self->content_webview = content_webview;

        orion_webview_tab_content_web_view_obtained(self);
    });
}
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

static void
orion_webview_tab_content_attached(GtkWidget* widget)
{
    orion::log_verbose("orion_webview_tab_content_attached");

    GTK_WIDGET_CLASS(orion_webview_tab_content_parent_class)->root(widget);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(widget);

    if (self->already_initialized || self->content_webview || self->webview_request_in_flight) return;

    if (self->is_lazy_unloaded || self->is_suspended)
    {
        orion_webview_tab_content_fetch_cached_favicon_for_lazy_tab(self);
        return;
    }

    orion_webview_tab_content_request_webview(self);
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
orion_webview_tab_content_apply_new_reader_mode_setting(OrionWebviewTabContent* self, orion::settings::ReaderModeWebsiteSetting value)
{
    if(value == orion::settings::ReaderModeWebsiteSetting::on)
    {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        if (!self->content_webview) return;
#endif
        self->reader_mode_enabled = true;
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_READER_MODE_ENABLED]);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        std::string& script_string = orion_app_get_script_string(orion::ScriptType::auto_reader);

        orion::str::PlaceholderMap map = {
            {"READER-EPOCH", self->cpp_data.current_reader_epoch}
        };

        std::string parsed_string = orion::str::parse_string_prepend_append_and_replace_placeholders(script_string, "", "", map, false);
        webkit_web_view_evaluate_javascript(self->content_webview, parsed_string.c_str(), parsed_string.length(),
            READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);
#endif
    }
    else
    {
        self->reader_mode_enabled = false;
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_READER_MODE_ENABLED]);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        orion_webview_tab_content_hide_reader_mode_webview(self);
#endif
    }
}

static std::string
figures_update_string(const std::string& for_property)
{
    return std::format(R"(
        var figures = document.getElementsByTagName('figure');
        for (var i = 0; i < figures.length; i++) {{
            figures[i].style.{} = document.body.style.{};
        }}
    )", for_property, for_property);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static void
reader_font_size_index_val_cb(gpointer data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(data);
    if(!self->reader_mode_webview) return;

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_VARIANT);
    if(!gtk_expression_watch_evaluate(self->reader_font_size_index_watch, &val)) return;

    GVariant* var = g_value_get_variant(&val);
    int64_t index = std::clamp(g_variant_get_int64(var), 0l, 11l);

    std::string setter_script = std::format(R"(
        reader.setCurrentTextSizeIndex({});
        reader.layOutContent();
    )", index);
    
    webkit_web_view_evaluate_javascript(self->reader_mode_webview, setter_script.c_str(), setter_script.length(), READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);

    g_value_unset(&val);
}

static void
reader_font_name_val_cb(gpointer data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(data);
    if(!self->reader_mode_webview) return;

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_VARIANT);
    if(!gtk_expression_watch_evaluate(self->reader_font_name_watch, &val)) return;

    GVariant* var = g_value_get_variant(&val);
    int64_t raw_value = g_variant_get_int64(var);

    orion::settings::Font new_font_name = orion::settings::Font(raw_value);
    
    std::string script = std::format(R"(
        document.body.classList.remove('{}');
        document.body.classList.add('{}');
        document.body.style.fontFamily = '{}';
        
        {}
    )", orion::font_name_to_css_class_name(self->cpp_data.prev_font_name), orion::font_name_to_css_class_name(new_font_name),
        orion::font_name_to_css_font_family(new_font_name), figures_update_string("fontFamily"));

    webkit_web_view_evaluate_javascript(self->reader_mode_webview, script.c_str(), script.length(), READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);

    self->cpp_data.prev_font_name = new_font_name; //sadly cannot avoid a race condition but it should be unlikely to trigger and makes for an only mild visual issue

    g_value_unset(&val);
}

static void
reader_text_alignment_val_cb(gpointer data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(data);
    if(!self->reader_mode_webview) return;

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_VARIANT);
    if(!gtk_expression_watch_evaluate(self->reader_text_alignment_watch, &val)) return;

    GVariant* var = g_value_get_variant(&val);
    int64_t raw_value = g_variant_get_int64(var);

    std::string text_alignment = text_alignment_to_css(orion::settings::TextAlignment(raw_value));

    std::string script = std::format(R"(
        document.body.style.textAlign = '{}';
        
        {}
    )", text_alignment, figures_update_string("textAlign"));

    webkit_web_view_evaluate_javascript(self->reader_mode_webview, script.c_str(), script.length(), READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);

    g_value_unset(&val);
}

static void
reader_background_type_val_cb(gpointer data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(data);
    if(!self->reader_mode_webview) return;

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_VARIANT);
    if(!gtk_expression_watch_evaluate(self->reader_background_type_watch, &val)) return;

    GVariant* var = g_value_get_variant(&val);
    int64_t raw_value = g_variant_get_int64(var);
    auto new_type = orion::settings::ReaderModeBackgroundType(raw_value);

    std::string script;
    
    for(auto type : enchantum::values<orion::settings::ReaderModeBackgroundType>)
    {
        if(type != new_type)
        {
            script.append(std::format("document.body.classList.remove('{}')\n", background_type_to_css(type)));
        }
    }
    script.append(std::format("document.body.classList.add('{}')\n", background_type_to_css(new_type)));
    script.append(R"(
        document.getElementById('h1-title').style.color = reader.bodyFontColor();
        document.getElementsByClassName('metadata singleline')[0].style.color = reader.bodyFontColor();
        document.querySelectorAll("table").forEach(item => item.style.color = reader.bodyFontColor());
        document.getElementById("article").querySelectorAll(".page, .metadata a[href]").forEach(item => item.style.color = reader.bodyFontColor());
    )");

    webkit_web_view_evaluate_javascript(self->reader_mode_webview, script.c_str(), script.length(), READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);

    g_value_unset(&val);
}

static void
reader_border_shadow_enabled_val_cb(gpointer data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(data);
    if(!self->reader_mode_webview) return;

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_VARIANT);
    if(!gtk_expression_watch_evaluate(self->reader_border_shadow_enabled_watch, &val)) return;

    GVariant* var = g_value_get_variant(&val);
    int64_t raw_value = g_variant_get_int64(var);
    auto enum_value = orion::settings::ReaderModeBorderShadowEnabled(raw_value);
    bool enabled = (enum_value == orion::settings::ReaderModeBorderShadowEnabled::on);

    orion::CssClass paper_shadow_info = reader_shadow_enabled_to_paper_shadow_css(enum_value);
    orion::CssClass background_colors_info = reader_shadow_enabled_to_background_color_css(enum_value);
    
    std::string script = std::format(R"(
        function removeBlock(id) {{
            var style = document.getElementById(id);
            if (style != null) {{
                style.remove();
            }}
        }}
        removeBlock('{}');
        removeBlock('{}');
    
        function addStyle(id, css) {{
            var head = document.head || document.getElementsByTagName('head')[0],
                style = document.createElement('style');

            style.type = 'text/css';
            style.appendChild(document.createTextNode(css));
            style.id = id;
            head.appendChild(style);
        }}
        {}
        addStyle('{}', `{}`);
    )", paper_shadow_info.id(), background_colors_info.id(), (enabled ? std::format("addStyle('{}', `{}`)", paper_shadow_info.id(), paper_shadow_info.css()) : ""),
        background_colors_info.id(), background_colors_info.css());

    webkit_web_view_evaluate_javascript(self->reader_mode_webview, script.c_str(), script.length(), READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);

    g_value_unset(&val);
}

static void
reader_document_width_val_cb(gpointer data)
{
    OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(data);
    if(!self->reader_mode_webview) return;

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_VARIANT);
    if(!gtk_expression_watch_evaluate(self->reader_document_width_watch, &val)) return;

    GVariant* var = g_value_get_variant(&val);
    int64_t raw_value = g_variant_get_int64(var);

    std::string script = orion::reader_mode_width_script(raw_value);

    webkit_web_view_evaluate_javascript(self->reader_mode_webview, script.c_str(), script.length(), READABILITY_SCRIPT_WORLD, NULL, NULL, NULL, NULL);

    g_value_unset(&val);
}
#endif

static void
orion_webview_tab_content_register_observers(OrionWebviewTabContent* self)
{
    orion::gtk::WeakRefWrapper self_weak(self);

    if (self->settings_observer.value) {
        orion::log_warning(
            "orion_webview_tab_content_register_observers: settings_observer already has a value, likely a bug");
    }

    // Page zoom per-website setting observer is needed to keep zoom level updated
    // when user changes it from Website Settings dialog
    self->settings_observer = global_core_api->settings_change().add_observer(
    [self_weak](const orion::SettingsChange& change){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        OrionWebviewTabContent* self = ORION_WEBVIEW_TAB_CONTENT(self_strong.get());
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        if (!self->content_webview || self->is_suspended || self->is_lazy_unloaded) {
            return;
        }
#endif
        GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
        if (!root || !MAIN_IS_WINDOW(root)) {
            orion::log_warning(
                "orion_webview_tab_content_register_observers: root is null or not a MainWindow");
            return;
        }

        orion::Uri current_uri = orion_webview_tab_content_get_uri(self);
        std::string website = current_uri.authority();

        for (const auto& setting : change.updated) {
            if (setting.key == WEBSITE_SETTING(page_zoom, website).key()) {
                orion_webview_tab_content_sync_webview_zoom_level(self);
            } else if (setting.key == orion::settings::websites::page_zoom_default_setting_for_all_websites.key()) {
                orion_webview_tab_content_sync_webview_zoom_level(self);
            } else if (setting.key == WEBSITE_SETTING(enable_content_blockers, website).key()) {
                bool new_value = false;
                VERIFY_LOG(orion::settings::unmarshal_value(setting.new_value, &new_value));
                orion_webview_tab_content_set_enable_content_blockers(self, new_value, true);
            } else if (setting.key == WEBSITE_SETTING(enable_intelligent_tracking_prevention, website).key()) {
                bool new_value = false;
                VERIFY_LOG(orion::settings::unmarshal_value(setting.new_value, &new_value));
                orion_webview_tab_content_set_enable_intelligent_tracking_prevention(self, new_value);
            } else if (setting.key == WEBSITE_SETTING(block_web_fonts, website).key()) {
                bool new_value = false;
                VERIFY_LOG(orion::settings::unmarshal_value(setting.new_value, &new_value));
                orion_webview_tab_content_set_block_web_fonts(self, new_value);
            } else if (setting.key == WEBSITE_SETTING(enable_javascript, website).key()) {
                bool new_value = false;
                VERIFY_LOG(orion::settings::unmarshal_value(setting.new_value, &new_value));
                orion_webview_tab_content_set_enable_javascript(self, new_value);
            } else if (setting.key == WEBSITE_SETTING(enable_cookies, website).key()) {
                bool new_value = false;
                VERIFY_LOG(orion::settings::unmarshal_value(setting.new_value, &new_value));
                // Possible improvement: call this only once per settings change, not for each webview tab content
                orion_webview_tab_content_set_enable_cookies(self, new_value);
            } else if (setting.key == WEBSITE_SETTING(autoplay_default_setting, website).key()) {
                // Per-site autoplay setting for this domain changed -> reload
                orion_webview_tab_content_reload(self);
            } else if (setting.key == orion::settings::websites::autoplay_default_setting_for_all_websites.key()) {
                // Global autoplay default changed -> reload only if this tab uses global default (per-site is not_set)
                orion_webview_tab_reload_on_default_autoplay_setting_change(self, website);
                
            } else if (setting.key == WEBSITE_SETTING(user_agent, website).key()) {
                // Per-site UA for this domain changed → always reload
                orion_webview_tab_content_reload(self);
            } else if (setting.key == orion::settings::websites::user_agent_default_setting_for_all_websites.key()) {
                // Default UA changed → reload only if this tab is using the default (per-site is automatic)
                orion_webview_tab_reload_on_default_user_agent_setting_change(self, website);
            } else if (setting.key == orion::settings::privacy::custom_user_agent.key()) {
                // Custom UA string changed → reload only if this tab is effectively using custom UA
                orion_webview_tab_reload_on_custom_user_agent_setting_change(self, website);
            } else if (setting.key == WEBSITE_SETTING(enable_reader_mode, website).key()) {
                orion::settings::ReaderModeWebsiteSetting new_value = orion::settings::ReaderModeWebsiteSetting::not_set;
                VERIFY_LOG(orion::settings::unmarshal_value(setting.new_value, &new_value));
                orion::log_verbose("reader mode setting value: %s", setting.new_value.c_str());
                orion_webview_tab_content_apply_new_reader_mode_setting(self, new_value);
            } else if (setting.key == orion::settings::websites::enable_reader_mode_default_setting_for_all_websites.key()) {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
                orion_webview_tab_content_check_reader_mode(self);
#endif
            }
        }
    });

    {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        GtkExpression* root_expression = gtk_property_expression_new(GTK_TYPE_WIDGET, NULL, "root");

        GtkExpression* font_size_index_action_expression = 
            orion::gtk::action_expression_new<"reader-mode-font-size-index">(gtk_expression_ref(root_expression));
        GtkExpression* font_name_action_expression = 
            orion::gtk::action_expression_new<"reader-mode-font-name">(gtk_expression_ref(root_expression));
        GtkExpression* text_alignment_action_expression = 
            orion::gtk::action_expression_new<"reader-mode-text-alignment">(gtk_expression_ref(root_expression));
        GtkExpression* background_type_action_expression = 
            orion::gtk::action_expression_new<"reader-mode-background-type">(gtk_expression_ref(root_expression));
        GtkExpression* border_shadow_enabled_action_expression = 
            orion::gtk::action_expression_new<"reader-mode-border-shadow-enabled">(gtk_expression_ref(root_expression));
        GtkExpression* document_width_action_expression = 
            orion::gtk::action_expression_new<"reader-mode-document-width">(root_expression);

        GtkExpression* font_size_index_value_expression = gtk_property_expression_new(G_TYPE_ACTION, font_size_index_action_expression, "state");
        GtkExpression* font_name_value_expression = gtk_property_expression_new(G_TYPE_ACTION, font_name_action_expression, "state");
        GtkExpression* text_alignment_value_expression = gtk_property_expression_new(G_TYPE_ACTION, text_alignment_action_expression, "state");
        GtkExpression* background_type_value_expression = gtk_property_expression_new(G_TYPE_ACTION, background_type_action_expression, "state");
        GtkExpression* border_shadow_enabled_value_expression = gtk_property_expression_new(G_TYPE_ACTION, border_shadow_enabled_action_expression, "state");
        GtkExpression* document_width_value_expression = gtk_property_expression_new(G_TYPE_ACTION, document_width_action_expression, "state");

        self->reader_font_size_index_watch = gtk_expression_watch(font_size_index_value_expression, self, reader_font_size_index_val_cb, self, NULL);
        self->reader_font_name_watch = gtk_expression_watch(font_name_value_expression, self, reader_font_name_val_cb, self, NULL);
        self->reader_text_alignment_watch = gtk_expression_watch(text_alignment_value_expression, self, reader_text_alignment_val_cb, self, NULL);
        self->reader_background_type_watch = gtk_expression_watch(background_type_value_expression, self, reader_background_type_val_cb, self, NULL);
        self->reader_border_shadow_enabled_watch = gtk_expression_watch(border_shadow_enabled_value_expression, self, reader_border_shadow_enabled_val_cb, self, NULL);
        self->reader_document_width_watch = gtk_expression_watch(document_width_value_expression, self, reader_document_width_val_cb, self, NULL);

        gtk_expression_unref(font_size_index_value_expression);
        gtk_expression_unref(font_name_value_expression);
        gtk_expression_unref(text_alignment_value_expression);
        gtk_expression_unref(background_type_value_expression);
        gtk_expression_unref(border_shadow_enabled_value_expression);
        gtk_expression_unref(document_width_value_expression);
#endif
    }
}

static void
orion_webview_tab_content_init(OrionWebviewTabContent* self)
{
    orion::log_verbose("orion_webview_tab_content_init");

    std::construct_at(&self->id);
    std::construct_at(&self->dto);
    std::construct_at(&self->uri);
    std::construct_at(&self->custom_uris_back_forward_list);
    std::construct_at(&self->show_favicons_inside_tabs_observer);
    std::construct_at(&self->always_show_website_titles_in_tabs_observer);
    std::construct_at(&self->title);
    std::construct_at(&self->login_url);
    std::construct_at(&self->blocked_popup_urls);
    std::construct_at(&self->settings_observer);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    std::construct_at(&self->current_page_resource_domains);
    std::construct_at(&self->current_page_seen_resource_hosts);
#endif

    std::construct_at(&self->cpp_data);
    self->last_active_monotonic_us = boottime_us();
    self->persist_state_timer_id = 0;
    self->persist_state_dirty = FALSE;
    self->outgoing_custom_widget = NULL;
    self->outgoing_custom_opacity = 0.0f;
    self->outgoing_custom_start_us = 0;
    self->outgoing_custom_tick_id = 0;

    orion_webview_tab_content_register_observers(self);
}

static void
orion_webview_tab_content_measure(GtkWidget* widget, GtkOrientation orientation, int for_size,
    int* min, int* nat, int* min_baseline, int* nat_baseline)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(widget);
    if(content->is_on_custom_widget && content->current_widget)
    {
        gtk_widget_measure(GTK_WIDGET(content->current_widget),
            orientation, for_size, min, nat, min_baseline, nat_baseline);
        return;
    }
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(content->content_webview)
    {
        gtk_widget_measure(GTK_WIDGET(content->content_webview),
            orientation, for_size, min, nat, min_baseline, nat_baseline);
        return;
    }
#endif
    if (min) *min = 0;
    if (nat) *nat = 0;
    if (min_baseline) *min_baseline = -1;
    if (nat_baseline) *nat_baseline = -1;
}

static void
orion_webview_tab_content_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(widget);
    content->width = width;
    content->height = height;
    if(content->current_widget)
    {
        gtk_widget_allocate(GTK_WIDGET(content->current_widget), width, height, baseline, NULL);
    }
    if(content->outgoing_custom_widget)
    {
        gtk_widget_allocate(GTK_WIDGET(content->outgoing_custom_widget), width, height, baseline, NULL);
    }
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(content->content_webview)
    {
        gtk_widget_allocate(GTK_WIDGET(content->content_webview), width, height, baseline, NULL);
    }

    if(content->reader_mode_webview)
    {
        float y_offset = height * (1.0f - content->reader_mode_upwards_coverage);
        graphene_point_t offset = {0.0f, y_offset};
        GskTransform* transform = gsk_transform_translate(NULL, &offset);
        gtk_widget_allocate(GTK_WIDGET(content->reader_mode_webview), width, height, baseline, transform);
    }
#endif
}

static void
orion_webview_tab_content_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionWebviewTabContent* content = ORION_WEBVIEW_TAB_CONTENT(widget);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if(content->reader_mode_upwards_coverage < 1.0f || content->anim_cb_id)
    {
        if(content->is_on_custom_widget && content->current_widget)
        {
            gtk_widget_snapshot_child(widget, GTK_WIDGET(content->current_widget), snapshot);
        }
        else if(content->content_webview)
        {
            gtk_widget_snapshot_child(widget, GTK_WIDGET(content->content_webview), snapshot);
        }
        if(content->outgoing_custom_widget && content->outgoing_custom_opacity > 0.004f)
        {
            gtk_snapshot_push_opacity(snapshot, content->outgoing_custom_opacity);
            gtk_widget_snapshot_child(widget, GTK_WIDGET(content->outgoing_custom_widget), snapshot);
            gtk_snapshot_pop(snapshot);
        }
    }
    if(content->reader_mode_webview && gtk_widget_get_visible(GTK_WIDGET(content->reader_mode_webview)))
    {
        if(content->anim_cb_id)
        {
            graphene_rect_t bounds = {{.x = 0, .y = 0}, {.width = (float)content->width, .height = (float)content->height}};
            gtk_snapshot_push_clip(snapshot, &bounds);
            gtk_widget_snapshot_child(widget, GTK_WIDGET(content->reader_mode_webview), snapshot);
            gtk_snapshot_pop(snapshot);
        }
        else
        {
            gtk_widget_snapshot_child(widget, GTK_WIDGET(content->reader_mode_webview), snapshot);
        }
    }
#else
    if(content->is_on_custom_widget && content->current_widget)
    {
        gtk_widget_snapshot_child(widget, GTK_WIDGET(content->current_widget), snapshot);
    }
#endif
}

static void
orion_webview_tab_content_class_init(OrionWebviewTabContentClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = orion_webview_tab_content_finalize;
    object_class->dispose = orion_webview_tab_content_dispose;
    object_class->set_property = orion_webview_tab_content_set_property;
    object_class->get_property = orion_webview_tab_content_get_property;

    obj_properties[PROP_ID] = g_param_spec_int64(
        "id", NULL, NULL, INT64_MIN, INT64_MAX, 0, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_TAB_TITLE] = g_param_spec_string(
        "tab-title", NULL, NULL, "", GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_ICON] = g_param_spec_object(
        "icon", NULL, NULL, G_TYPE_ICON, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_LOADING] = g_param_spec_boolean(
        "is-loading", NULL, NULL, false, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_SUSPENDED] = g_param_spec_boolean(
        "is-suspended", NULL, NULL, false, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_URI] = g_param_spec_string(
        "uri", NULL, NULL, "", GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_CAN_GO_BACK] = g_param_spec_boolean(
        "can-go-back", NULL, NULL, false, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_CAN_GO_FORWARD] = g_param_spec_boolean(
        "can-go-forward", NULL, NULL, false, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_BLOCKED_POPUPS_COUNT] = g_param_spec_uint(
        "blocked-popups-count", NULL, NULL, 0, G_MAXUINT, 0, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_READERABLE] = g_param_spec_boolean("is-readerable", NULL, NULL, false,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_READER_MODE_ENABLED] = g_param_spec_boolean("reader-mode-enabled", NULL, NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_PLAYING_AUDIO] = g_param_spec_boolean("is-playing-audio", NULL, NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_MUTED] = g_param_spec_boolean("is-muted", NULL, NULL, false,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_CAMERA] = g_param_spec_boolean("is-capturing-camera", NULL, NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_MICROPHONE] = g_param_spec_boolean("is-capturing-microphone", NULL, NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_DISPLAY] = g_param_spec_boolean("is-capturing-display", NULL, NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_MEDIA] = g_param_spec_boolean("is-capturing-media", NULL, NULL, false,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_TLS_STATUS] = g_param_spec_int64("tls-status", NULL, NULL, INT64_MIN, INT64_MAX, gint64(orion::TlsStatus::none),
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_BACK_LIST] = g_param_spec_boxed("back-list", NULL, NULL, APP_TYPE_BACK_FORWARD_LIST,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_FORWARD_LIST] = g_param_spec_boxed("forward-list", NULL, NULL, APP_TYPE_BACK_FORWARD_LIST,
        GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, N_PROPS, obj_properties);

    obj_signals[SIG_ELEMENT_PICKER_PICK] = g_signal_new("element-picker-pick",
        orion_webview_tab_content_get_type(),
        GSignalFlags(0),
        0,
        NULL,
        NULL,
        NULL,
        G_TYPE_NONE,
        3,
        G_TYPE_BOOLEAN, //true -> erase, false -> reinstate
        G_TYPE_STRING,  //selector
        G_TYPE_STRING   //host
    );
    //NOTE: this is also manually emitted upon this widget's unmap, so that
    //we emit this even when we get destroyed before we receive the ipc from webkit to emit
    obj_signals[SIG_ELEMENT_PICKER_FAIL] = g_signal_new("element-picker-fail",
        orion_webview_tab_content_get_type(),
        GSignalFlags(0),
        0,
        NULL,
        NULL,
        NULL,
        G_TYPE_NONE,
        0
    );
    obj_signals[SIG_CURRENT_PAGE_RESOURCES_CHANGED] = g_signal_new(
        "current-page-resources-changed",
        orion_webview_tab_content_get_type(),
        GSignalFlags(0),
        0,
        NULL,
        NULL,
        NULL,
        G_TYPE_NONE,
        0
    );

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->unmap = orion_webview_tab_content_unmap;
    widget_class->root = orion_webview_tab_content_attached;
    widget_class->measure = orion_webview_tab_content_measure;
    widget_class->size_allocate = orion_webview_tab_content_size_allocate;
    widget_class->snapshot = orion_webview_tab_content_snapshot;
}

//endregion
