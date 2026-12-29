#define ENABLE_VERBOSE_LOGS 0
#define ENABLE_WRITE_CONSOLE_MESSAGES_TO_STDOUT FALSE
#define ENABLE_CONTENT_BLOCK_FILTERS 1

#include "webview_factory_host.h"
#include "webextensions/webview_host.h"
#include "util/file_util.h"
#include "common/src/log.h"
#include "common/src/memory.h"
#include "core/core_api.h"
#include "common/src/uri.h"
#include "common/src/string_util.h"
#include "app.h"

#include "content_block/embedded_filter_lists.h"

#include <glib.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <cairo/cairo.h>
#include <libsoup/soup.h>
#include <dlfcn.h>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#   include "util/activity_monitor_reporter.h"
#   include "window/main_window/main_window.h"
#   include "window/main_window/js_sidebar/js_sidebar.h"
#   include "window/extension_permission_prompt.h"
#   include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#   include "window/orion_webview_tabview_widgets/orion_webkit_webview.h"
#   include <jsc/jsc.h>
#endif

#include <rfl/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unordered_map>
#include <unistd.h>
#include <vector>

#include <core/core_api.h>
#include <core/webkit_bridge.h>
#include <core/downloader.h>
#include <core/settings.h>
#include <core/webextensions/runtime.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/web_view.h>

#include <common/src/defer.h>
#include <common/src/memory.h>
#include <common/src/uri.h>
#include <common/src/string_util.h>
#include <common/src/time_util.h>
#include <common/src/log.h>

#include "util/downloads_util.h"
#include "util/file_util.h"
#include "util/cookies_util.h"
#include "util/apple_silicon.h"
#include "util/power_efficiency.h"
#include "util/mpris_service.h"


namespace WebExtensions {

std::atomic<int> global_webview_factory_count = 0;

}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT


using namespace std::literals::chrono_literals;

namespace WebExtensions {

typedef std::function<void(WebExtensionWebViewFactory*)> InitializeReply;

class WebExtensionWebViewFactoryImpl
    : public WebExtensionWebViewFactory {
public:
    explicit WebExtensionWebViewFactoryImpl(
        orion::bridge::WebViewFactoryBridge& bridge);

    ~WebExtensionWebViewFactoryImpl();
    void initialize_platform() override;
    void web_view_for_content(WebViewReply reply) override;
    WebViewRef web_view_for_content_synchronous(WebViewRef related_webview) override;
    void web_view_for_extension_popup(orion::ExtensionId extension_id, WebViewReply reply) override;
    bool show_extension_background_web_inspector(orion::ExtensionId extension_id) override;
    void update_background_pages(const WebExtensionBackgroundPagesChange& change) override;
    void register_scheme(
        const WebExtensionSchemeRegistration& registration,
        WebExtensionSchemeRequestHandler handler
    ) override;
    OpaqueNetworkSession* network_session() override;
    std::vector<orion::gtk::WeakRefWrapper> web_views() override;
    orion::Observable<WebViewMapChange>& web_views_change() const override;
    void set_web_views_observer(orion::ObserverId observer_id) override;
    orion::ObserverId web_views_observer() const override;
    ContentFilterStore* filter_store() override;
public:
    void on_gresource_font_scheme_request(WebKitURISchemeRequest* request);
    void on_orion_scheme_request(WebKitURISchemeRequest* request);
protected:
    WebKitNetworkSession* sync_network_session();
    WebKitWebContext* sync_web_context();
    WebKitUserContentFilterStore* sync_dnr_filter_store();
    void configure_spellcheck(WebKitWebContext* context);
    WebViewRef sync_web_view_common(WebViewRef related_view, bool is_background_view = false);
    WebViewRef sync_web_view_for_content(WebViewRef related_view = nullptr);
    WebViewRef sync_web_view_for_extension_popup(orion::ExtensionId extension_id, WebViewRef related_view = nullptr);
private:
    UNIQUE_PTR(WebKitWebContext, g_object_unref) m_context = nullptr;
    UNIQUE_PTR(WebKitNetworkSession, g_object_unref) m_network_session = nullptr;
    UNIQUE_PTR(WebKitUserContentFilterStore, g_object_unref) m_dnr_filter_store = nullptr;
    std::map<std::string, WebKitUserContentFilter*> m_dnr_filters;
    std::vector<orion::gtk::WeakRefWrapper> m_orion_webkit_webviews; // managers of individual webviews
    const std::unique_ptr<orion::Observable<WebViewMapChange>> m_orion_webkit_webviews_change;
    orion::ObserverId m_web_views_observer{};
    orion::ObserverId m_spellcheck_setting_observer{};
    ContentFilterStore m_filter_store{};
    std::map<orion::ExtensionId, WebViewRef> m_background_web_views;
    std::map<orion::ExtensionId, WebViewRef> m_offscreen_web_views;
    std::map<orion::ExtensionId, WebViewRef> m_side_panel_web_views;
};

WebExtensionWebViewFactoryImpl::WebExtensionWebViewFactoryImpl(
    orion::bridge::WebViewFactoryBridge& bridge) :
      WebExtensionWebViewFactory(bridge)
    , m_orion_webkit_webviews_change(std::make_unique<orion::Observable<WebViewMapChange>>())
{
    global_webview_factory_count.fetch_add(1, std::memory_order_relaxed);

    orion::log_verbose(
        "WebExtensionWebViewFactoryImpl: profile_id=%lld private=%d ptr=%p",
        profile_id(),
        static_cast<int>(private_mode()),
        this
    );
}

WebExtensionWebViewFactoryImpl::~WebExtensionWebViewFactoryImpl()
{
    if(auto world = parent_world().lock()) {
        if(auto* runtime = world->runtime()) {
            runtime->set_platform_bridge(WebExtensionPlatformBridge{});
        }
    }
    if (global_core_api && m_spellcheck_setting_observer != orion::ObserverId(0)) {
        global_core_api->settings_change().clear_observer(&m_spellcheck_setting_observer);
    }

    // Stop core dispatch before releasing any native state.
    detach();
    global_webview_factory_count.fetch_sub(1, std::memory_order_relaxed);

    m_background_web_views.clear();
    m_offscreen_web_views.clear();
    m_side_panel_web_views.clear();
    for(auto& [id, filter] : m_dnr_filters) {
        if(filter) {
            webkit_user_content_filter_unref(filter);
        }
    }
    m_dnr_filters.clear();

    // Must be called only when no GAsyncReadyCallback (of each individual store) is pending because we must not
    // unref the store if these callbacks (save, load etc.) are still pending
    orion::contentblock::free_embedded_filter_lists(this);

    orion::check_observers(*m_orion_webkit_webviews_change, "webview map");
    
    orion::log_verbose(
        "~WebExtensionWebViewFactoryImpl: ptr=%p", this
    );
}

namespace {

std::vector<MainWindow*>
matching_main_windows(orion::ProfileId profile_id, orion::PrivateMode private_mode)
{
    std::vector<MainWindow*> out;
    GApplication* app = g_application_get_default();
    if(!app || !GTK_IS_APPLICATION(app)) return out;
    for(GList* l = gtk_application_get_windows(GTK_APPLICATION(app)); l != nullptr; l = l->next) {
        if(!MAIN_IS_WINDOW(l->data)) continue;
        MainWindow* win = MAIN_WINDOW(l->data);
        if(main_window_get_current_profile_id(win) == profile_id
            && main_window_get_private_mode(win) == private_mode) {
            out.push_back(win);
        }
    }
    return out;
}

MainWindow*
find_main_window_by_id(
    orion::ProfileId profile_id,
    orion::PrivateMode private_mode,
    int64_t window_id)
{
    for(MainWindow* win : matching_main_windows(profile_id, private_mode)) {
        if(main_window_get_window_id(win).value == window_id) {
            return win;
        }
    }
    return nullptr;
}

std::pair<MainWindow*, OrionWebviewTabContent*>
find_tab_content_by_id(
    orion::ProfileId profile_id,
    orion::PrivateMode private_mode,
    int64_t tab_id)
{
    for(MainWindow* win : matching_main_windows(profile_id, private_mode)) {
        if(OrionWebviewTabContent* tc =
               main_window_get_orion_webview_tab_content_by_tab_id(win, orion::TabId(tab_id))) {
            return {win, tc};
        }
    }
    return {nullptr, nullptr};
}

MainWindow*
find_active_or_first_main_window(
    orion::ProfileId profile_id,
    orion::PrivateMode private_mode)
{
    auto wins = matching_main_windows(profile_id, private_mode);
    if(wins.empty()) return nullptr;
    if(GApplication* app = g_application_get_default(); app && GTK_IS_APPLICATION(app)) {
        GtkWindow* active = gtk_application_get_active_window(GTK_APPLICATION(app));
        if(active && MAIN_IS_WINDOW(active)) {
            MainWindow* active_mw = MAIN_WINDOW(active);
            for(MainWindow* w : wins) {
                if(w == active_mw) return w;
            }
        }
    }
    return wins.front();
}

WebExtensionCookie
soup_cookie_to_extension_cookie(SoupCookie* sc, orion::PrivateMode private_mode)
{
    WebExtensionCookie c;
    const char* name = soup_cookie_get_name(sc);
    const char* value = soup_cookie_get_value(sc);
    const char* domain = soup_cookie_get_domain(sc);
    const char* path = soup_cookie_get_path(sc);
    c.name = name ? name : "";
    c.value = value ? value : "";
    c.domain = domain ? domain : "";
    c.host_only = !c.domain.empty() && c.domain.front() != '.';
    c.path = (path && *path) ? path : "/";
    c.secure = soup_cookie_get_secure(sc) != FALSE;
    c.http_only = soup_cookie_get_http_only(sc) != FALSE;
    switch(soup_cookie_get_same_site_policy(sc)) {
    case SOUP_SAME_SITE_POLICY_NONE:
        c.same_site = "no_restriction";
        break;
    case SOUP_SAME_SITE_POLICY_STRICT:
        c.same_site = "strict";
        break;
    case SOUP_SAME_SITE_POLICY_LAX:
    default:
        c.same_site = "lax";
        break;
    }
    if(GDateTime* expires = soup_cookie_get_expires(sc)) {
        c.session = false;
        c.expiration_date = static_cast<double>(g_date_time_to_unix(expires));
    } else {
        c.session = true;
    }
    c.store_id = private_mode == orion::PrivateMode::yes ? "1" : "0";
    return c;
}

} // namespace

WebKitUserContentFilterStore*
WebExtensionWebViewFactoryImpl::sync_dnr_filter_store()
{
    if(!m_dnr_filter_store) {
        std::vector<std::string> dir = WebExtensionWebViewFactory::get_profile_path_parts(
            profile_id(), private_mode());
        dir.push_back("dnr_filters");
        const std::string path = orion::str::join_strings(dir, G_DIR_SEPARATOR_S);
        g_mkdir_with_parents(path.c_str(), 0700);
        m_dnr_filter_store.reset(webkit_user_content_filter_store_new(path.c_str()));
    }
    return m_dnr_filter_store.get();
}

void
WebExtensionWebViewFactoryImpl::initialize_platform()
{
#if ENABLE_CONTENT_BLOCK_FILTERS
    orion::contentblock::setup_filter_lists(this);
#endif

    auto world = parent_world().lock();
    auto* runtime = world ? world->runtime() : nullptr;
    if(!runtime) return;

    const orion::ProfileId pid = profile_id();
    const orion::PrivateMode pmode = private_mode();
    std::weak_ptr<WebExtensionWebViewFactory> weak_factory = weak_from_this();

    WebExtensionPlatformBridge bridge;

    bridge.reload_tab = [pid, pmode](int64_t tab_id, bool bypass_cache) {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        if(!tc) return false;
        if(bypass_cache) orion_webview_tab_content_reload_bypass_cache(tc);
        else orion_webview_tab_content_reload(tc);
        return true;
    };

    bridge.load_tab_url = [pid, pmode](int64_t tab_id, const std::string& url) {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        if(!tc) return false;
        orion_webview_tab_content_load_uri(tc, orion::Uri::parse_strict(url.c_str()));
        if (win && main_window_get_current_tab_content(win) == tc &&
            !url.empty() && url != "about:blank" && url != "orion://newtab" && url != "orion://newtab/") {
            main_window_focus_page_content_for_navigation(win);
        }
        return true;
    };

    bridge.activate_tab = [pid, pmode](int64_t tab_id) {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        if(!win || !tc) return false;
        orion::TabDto dto;
        dto.id = orion::TabId(tab_id);
        dto.window_id = main_window_get_window_id(win);
        dto.uri = orion_webview_tab_content_get_uri(tc).to_string();
        dto.name = orion_webview_tab_content_get_title(tc);
        main_window_switch_to_tab(win, dto);
        return true;
    };

    bridge.set_tab_muted = [pid, pmode](int64_t tab_id, bool muted) {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        if(!tc) return false;
        orion_webview_tab_content_set_is_muted(tc, muted ? TRUE : FALSE);
        return true;
    };

    bridge.go_back = [pid, pmode](int64_t tab_id) {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        if(!tc) return false;
        orion_webview_tab_content_go_back(tc);
        return true;
    };

    bridge.go_forward = [pid, pmode](int64_t tab_id) {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        if(!tc) return false;
        orion_webview_tab_content_go_forward(tc);
        return true;
    };

    auto is_scriptable_web_view_uri = [](const gchar* uri) -> bool {
        if(!uri || !*uri) return false;
        return g_ascii_strncasecmp(uri, "http://", 7) == 0
            || g_ascii_strncasecmp(uri, "https://", 8) == 0;
    };

    bridge.evaluate_script = [pid, pmode, is_scriptable_web_view_uri](
        int64_t tab_id,
        const std::string& script,
        const std::string& script_world,
        const std::string& source_uri,
        std::function<void(std::optional<std::string>, std::optional<std::string>)> completion)
    {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        WebKitWebView* wv = tc ? orion_webview_tab_content_get_webview(tc) : nullptr;
        if(!wv) {
            if(completion) completion(std::nullopt, std::string("No active WebView for tab"));
            return;
        }
        if(!is_scriptable_web_view_uri(webkit_web_view_get_uri(wv))) {
            if(completion) completion(std::nullopt, std::string("Cannot access contents of this URL"));
            return;
        }
        using EvalCb = std::function<void(std::optional<std::string>, std::optional<std::string>)>;
        auto* cb_ptr = new EvalCb(std::move(completion));
        webkit_web_view_evaluate_javascript(
            wv,
            script.c_str(),
            static_cast<gssize>(script.size()),
            script_world.empty() ? nullptr : script_world.c_str(),
            source_uri.empty() ? nullptr : source_uri.c_str(),
            nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<EvalCb> cb(static_cast<EvalCb*>(user_data));
                GError* err = nullptr;
                JSCValue* val = webkit_web_view_evaluate_javascript_finish(
                    WEBKIT_WEB_VIEW(source), res, &err);
                if(err) {
                    const std::string msg = err->message ? err->message : "Script evaluation failed";
                    g_error_free(err);
                    if(*cb) (*cb)(std::nullopt, msg);
                    return;
                }
                std::string result_json = "null";
                if(val) {
                    if(!jsc_value_is_undefined(val)) {
                        gchar* json = jsc_value_to_json(val, 0);
                        if(json) {
                            result_json = json;
                            g_free(json);
                        }
                    }
                    g_object_unref(val);
                }
                if(*cb) (*cb)(result_json, std::nullopt);
            },
            cb_ptr);
    };

    bridge.insert_css = [pid, pmode, is_scriptable_web_view_uri](
        int64_t tab_id,
        const std::string& style_id,
        const std::string& css,
        bool,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        WebKitWebView* wv = tc ? orion_webview_tab_content_get_webview(tc) : nullptr;
        if(!wv) {
            if(completion) completion(std::string("No active WebView for tab"));
            return;
        }
        if(!is_scriptable_web_view_uri(webkit_web_view_get_uri(wv))) {
            if(completion) completion(std::string("Cannot access contents of this URL"));
            return;
        }
        const std::string js =
            "((function(){const id=" + rfl::json::write(style_id) + ";"
            "let el=document.querySelector('style[data-orion-ext-css='+JSON.stringify(id)+']');"
            "if(!el){el=document.createElement('style');el.setAttribute('data-orion-ext-css',id);"
            "(document.head||document.documentElement).appendChild(el);}"
            "el.textContent=" + rfl::json::write(css) + ";return true;})())";
        using VoidCb = std::function<void(std::optional<std::string>)>;
        auto* cb_ptr = new VoidCb(std::move(completion));
        webkit_web_view_evaluate_javascript(
            wv, js.c_str(), static_cast<gssize>(js.size()),
            nullptr, nullptr, nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<VoidCb> cb(static_cast<VoidCb*>(user_data));
                GError* err = nullptr;
                JSCValue* val = webkit_web_view_evaluate_javascript_finish(
                    WEBKIT_WEB_VIEW(source), res, &err);
                if(val) g_object_unref(val);
                if(err) {
                    const std::string msg = err->message ? err->message : "insertCSS failed";
                    g_error_free(err);
                    if(*cb) (*cb)(msg);
                    return;
                }
                if(*cb) (*cb)(std::nullopt);
            },
            cb_ptr);
    };

    bridge.remove_css = [pid, pmode, is_scriptable_web_view_uri](
        int64_t tab_id,
        const std::string& style_id,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto [win, tc] = find_tab_content_by_id(pid, pmode, tab_id);
        WebKitWebView* wv = tc ? orion_webview_tab_content_get_webview(tc) : nullptr;
        if(!wv) {
            if(completion) completion(std::nullopt);
            return;
        }
        if(!is_scriptable_web_view_uri(webkit_web_view_get_uri(wv))) {
            if(completion) completion(std::string("Cannot access contents of this URL"));
            return;
        }
        const std::string js =
            "((function(){const id=" + rfl::json::write(style_id) + ";"
            "document.querySelectorAll('style[data-orion-ext-css='+JSON.stringify(id)+']')"
            ".forEach(el=>el.remove());return true;})())";
        using VoidCb = std::function<void(std::optional<std::string>)>;
        auto* cb_ptr = new VoidCb(std::move(completion));
        webkit_web_view_evaluate_javascript(
            wv, js.c_str(), static_cast<gssize>(js.size()),
            nullptr, nullptr, nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<VoidCb> cb(static_cast<VoidCb*>(user_data));
                GError* err = nullptr;
                JSCValue* val = webkit_web_view_evaluate_javascript_finish(
                    WEBKIT_WEB_VIEW(source), res, &err);
                if(val) g_object_unref(val);
                if(err) {
                    const std::string msg = err->message ? err->message : "removeCSS failed";
                    g_error_free(err);
                    if(*cb) (*cb)(msg);
                    return;
                }
                if(*cb) (*cb)(std::nullopt);
            },
            cb_ptr);
    };

    bridge.capture_visible_tab = [pid, pmode](
        std::optional<int64_t> window_id,
        const std::string&,
        int,
        std::function<void(std::optional<std::string>, std::optional<std::string>)> completion)
    {
        MainWindow* target_win = nullptr;
        if(window_id) {
            target_win = find_main_window_by_id(pid, pmode, *window_id);
        } else {
            auto wins = matching_main_windows(pid, pmode);
            for(MainWindow* w : wins) {
                if(gtk_window_is_active(GTK_WINDOW(w))) {
                    target_win = w;
                    break;
                }
            }
            if(!target_win && !wins.empty()) target_win = wins.front();
        }
        OrionWebviewTabContent* tc = target_win ? main_window_get_current_tab_content(target_win) : nullptr;
        WebKitWebView* wv = tc ? orion_webview_tab_content_get_displayed_webview(tc) : nullptr;
        if(!wv && tc) wv = orion_webview_tab_content_get_webview(tc);
        if(!wv) {
            if(completion) completion(std::nullopt, std::string("No visible tab WebView to capture"));
            return;
        }
        using SnapCb = std::function<void(std::optional<std::string>, std::optional<std::string>)>;
        auto* cb_ptr = new SnapCb(std::move(completion));
        webkit_web_view_get_snapshot(
            wv,
            WEBKIT_SNAPSHOT_REGION_VISIBLE,
            WEBKIT_SNAPSHOT_OPTIONS_NONE,
            nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<SnapCb> cb(static_cast<SnapCb*>(user_data));
                GError* err = nullptr;
                GdkTexture* texture = webkit_web_view_get_snapshot_finish(
                    WEBKIT_WEB_VIEW(source), res, &err);
                if(err || !texture) {
                    const std::string msg = (err && err->message)
                        ? err->message
                        : "Failed to capture visible tab snapshot";
                    if(err) g_error_free(err);
                    if(*cb) (*cb)(std::nullopt, msg);
                    return;
                }
                GBytes* png = gdk_texture_save_to_png_bytes(texture);
                g_object_unref(texture);
                if(!png) {
                    if(*cb) (*cb)(std::nullopt, std::string("Failed to encode snapshot PNG"));
                    return;
                }
                gsize sz = 0;
                const guchar* data = static_cast<const guchar*>(g_bytes_get_data(png, &sz));
                gchar* b64 = g_base64_encode(data, sz);
                g_bytes_unref(png);
                std::string data_url = "data:image/png;base64,";
                if(b64) {
                    data_url += b64;
                    g_free(b64);
                }
                if(*cb) (*cb)(std::move(data_url), std::nullopt);
            },
            cb_ptr);
    };

    bridge.add_user_script_to_all_views = [weak_factory](
        const std::vector<std::string>& matches,
        const std::vector<std::string>& exclude_matches,
        const std::string& script,
        const std::string& script_world,
        bool document_start,
        bool all_frames)
    {
        auto factory = weak_factory.lock();
        if(!factory || matches.empty()) return;
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());

        std::vector<const char*> allow_ptrs;
        for(const auto& m : matches) allow_ptrs.push_back(m.c_str());
        allow_ptrs.push_back(nullptr);
        std::vector<const char*> block_ptrs;
        for(const auto& e : exclude_matches) block_ptrs.push_back(e.c_str());
        block_ptrs.push_back(nullptr);

        const auto frames = all_frames
            ? WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES
            : WEBKIT_USER_CONTENT_INJECT_TOP_FRAME;
        const auto time = document_start
            ? WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START
            : WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END;

        UNIQUE_PTR(WebKitUserScript, webkit_user_script_unref) user_script(
            script_world.empty()
                ? webkit_user_script_new(
                    script.c_str(), frames, time, allow_ptrs.data(),
                    exclude_matches.empty() ? nullptr : block_ptrs.data())
                : webkit_user_script_new_for_world(
                    script.c_str(), frames, time, script_world.c_str(), allow_ptrs.data(),
                    exclude_matches.empty() ? nullptr : block_ptrs.data()));

        for(auto it = impl->m_orion_webkit_webviews.begin();
            it != impl->m_orion_webkit_webviews.end();) {
            auto obj = it->lock();
            if(!obj) {
                it = impl->m_orion_webkit_webviews.erase(it);
                continue;
            }
            WebKitUserContentManager* ucm =
                webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(obj.get()));
            if(ucm) {
                webkit_user_content_manager_add_script(ucm, user_script.get());
            }
            ++it;
        }
    };

    bridge.open_window = [pid, pmode](
        int64_t window_id,
        std::optional<int> width,
        std::optional<int> height,
        bool focused,
        const std::string& state)
    {
        GApplication* app = g_application_get_default();
        if(!app) return;
        main_window_new_from_backend(
            app, pid, orion::WindowId(window_id), pmode,
            [width, height, focused, state](MainWindow* win) {
                if(!win) return;
                if(width || height) {
                    gtk_window_set_default_size(
                        GTK_WINDOW(win), width.value_or(-1), height.value_or(-1));
                }
                if(state == "maximized") gtk_window_maximize(GTK_WINDOW(win));
                else if(state == "fullscreen") gtk_window_fullscreen(GTK_WINDOW(win));
                else if(state == "minimized") gtk_window_minimize(GTK_WINDOW(win));
                if(focused) main_window_focus(win);
            });
    };

    bridge.update_window = [pid, pmode](
        int64_t window_id,
        std::optional<int> width,
        std::optional<int> height,
        std::optional<bool> focused,
        std::optional<std::string> state)
    {
        MainWindow* win = find_main_window_by_id(pid, pmode, window_id);
        if(!win) return false;
        if(width || height) {
            const int cur_w = gtk_widget_get_width(GTK_WIDGET(win));
            const int cur_h = gtk_widget_get_height(GTK_WIDGET(win));
            gtk_window_set_default_size(
                GTK_WINDOW(win), width.value_or(cur_w), height.value_or(cur_h));
        }
        if(state) {
            if(*state == "maximized") gtk_window_maximize(GTK_WINDOW(win));
            else if(*state == "fullscreen") gtk_window_fullscreen(GTK_WINDOW(win));
            else if(*state == "minimized") gtk_window_minimize(GTK_WINDOW(win));
            else if(*state == "normal") {
                if(gtk_window_is_fullscreen(GTK_WINDOW(win))) gtk_window_unfullscreen(GTK_WINDOW(win));
                if(gtk_window_is_maximized(GTK_WINDOW(win))) gtk_window_unmaximize(GTK_WINDOW(win));
            }
        }
        if(focused && *focused) {
            main_window_focus(win);
        }
        return true;
    };

    bridge.close_window = [pid, pmode](int64_t window_id) {
        MainWindow* win = find_main_window_by_id(pid, pmode, window_id);
        if(!win) return false;
        main_window_close(win);
        return true;
    };

    bridge.get_window_geometry = [pid, pmode](int64_t window_id) {
        WebExtensionWindowGeometry geom;
        MainWindow* win = find_main_window_by_id(pid, pmode, window_id);
        if(!win) return geom;
        geom.exists = true;
        geom.focused = gtk_window_is_active(GTK_WINDOW(win)) != FALSE;
        geom.left = 0;
        geom.top = 0;
        geom.width = gtk_widget_get_width(GTK_WIDGET(win));
        geom.height = gtk_widget_get_height(GTK_WIDGET(win));
        if(gtk_window_is_fullscreen(GTK_WINDOW(win))) geom.state = "fullscreen";
        else if(gtk_window_is_maximized(GTK_WINDOW(win))) geom.state = "maximized";
        else geom.state = "normal";
        return geom;
    };

    bridge.cookies_get_all = [weak_factory, pmode](
        const std::optional<std::string>& url,
        std::function<void(std::vector<WebExtensionCookie>, std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion({}, std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        WebKitCookieManager* cm = webkit_network_session_get_cookie_manager(impl->sync_network_session());
        struct Ctx {
            orion::PrivateMode private_mode;
            bool by_url;
            std::function<void(std::vector<WebExtensionCookie>, std::optional<std::string>)> cb;
        };
        auto* ctx = new Ctx{pmode, url.has_value() && !url->empty(), std::move(completion)};
        auto finish_cb = [](GObject* source, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<Ctx> c(static_cast<Ctx*>(user_data));
            GError* err = nullptr;
            GList* list = c->by_url
                ? webkit_cookie_manager_get_cookies_finish(WEBKIT_COOKIE_MANAGER(source), res, &err)
                : webkit_cookie_manager_get_all_cookies_finish(WEBKIT_COOKIE_MANAGER(source), res, &err);
            if(err) {
                const std::string msg = err->message ? err->message : "Failed to read cookies";
                g_error_free(err);
                if(c->cb) c->cb({}, msg);
                return;
            }
            std::vector<WebExtensionCookie> out;
            for(GList* l = list; l != nullptr; l = l->next) {
                if(auto* sc = static_cast<SoupCookie*>(l->data)) {
                    out.push_back(soup_cookie_to_extension_cookie(sc, c->private_mode));
                }
            }
            g_list_free_full(list, reinterpret_cast<GDestroyNotify>(soup_cookie_free));
            if(c->cb) c->cb(std::move(out), std::nullopt);
        };
        if(ctx->by_url) {
            webkit_cookie_manager_get_cookies(cm, url->c_str(), nullptr, finish_cb, ctx);
        } else {
            webkit_cookie_manager_get_all_cookies(cm, nullptr, finish_cb, ctx);
        }
    };

    bridge.cookies_set = [weak_factory](
        const WebExtensionCookie& cookie,
        std::function<void(std::optional<WebExtensionCookie>, std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::nullopt, std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        WebKitCookieManager* cm = webkit_network_session_get_cookie_manager(impl->sync_network_session());

        SoupCookie* sc = soup_cookie_new(
            cookie.name.c_str(),
            cookie.value.c_str(),
            cookie.domain.c_str(),
            cookie.path.empty() ? "/" : cookie.path.c_str(),
            -1);
        soup_cookie_set_secure(sc, cookie.secure ? TRUE : FALSE);
        soup_cookie_set_http_only(sc, cookie.http_only ? TRUE : FALSE);
        if(cookie.same_site == "strict") {
            soup_cookie_set_same_site_policy(sc, SOUP_SAME_SITE_POLICY_STRICT);
        } else if(cookie.same_site == "no_restriction") {
            soup_cookie_set_same_site_policy(sc, SOUP_SAME_SITE_POLICY_NONE);
        } else {
            soup_cookie_set_same_site_policy(sc, SOUP_SAME_SITE_POLICY_LAX);
        }
        if(cookie.expiration_date) {
            GDateTime* dt = g_date_time_new_from_unix_utc(static_cast<gint64>(*cookie.expiration_date));
            if(dt) {
                soup_cookie_set_expires(sc, dt);
                g_date_time_unref(dt);
            }
        }

        struct Ctx {
            WebExtensionCookie cookie;
            std::function<void(std::optional<WebExtensionCookie>, std::optional<std::string>)> cb;
        };
        auto* ctx = new Ctx{cookie, std::move(completion)};
        webkit_cookie_manager_add_cookie(
            cm, sc, nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Ctx> c(static_cast<Ctx*>(user_data));
                GError* err = nullptr;
                const gboolean ok = webkit_cookie_manager_add_cookie_finish(
                    WEBKIT_COOKIE_MANAGER(source), res, &err);
                if(!ok || err) {
                    const std::string msg = (err && err->message) ? err->message : "Failed to set cookie";
                    if(err) g_error_free(err);
                    if(c->cb) c->cb(std::nullopt, msg);
                    return;
                }
                if(c->cb) c->cb(std::move(c->cookie), std::nullopt);
            },
            ctx);
        soup_cookie_free(sc);
    };

    bridge.cookies_remove = [weak_factory](
        const std::string& url,
        const std::string& name,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        WebKitCookieManager* cm = webkit_network_session_get_cookie_manager(impl->sync_network_session());
        struct Ctx {
            std::string name;
            std::function<void(std::optional<std::string>)> cb;
        };
        auto* ctx = new Ctx{name, std::move(completion)};
        webkit_cookie_manager_get_cookies(
            cm, url.c_str(), nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Ctx> c(static_cast<Ctx*>(user_data));
                GError* err = nullptr;
                GList* list = webkit_cookie_manager_get_cookies_finish(
                    WEBKIT_COOKIE_MANAGER(source), res, &err);
                if(err) {
                    const std::string msg = err->message ? err->message : "Failed to locate cookie";
                    g_error_free(err);
                    if(c->cb) c->cb(msg);
                    return;
                }
                std::vector<SoupCookie*> matches;
                for(GList* l = list; l != nullptr; l = l->next) {
                    auto* sc = static_cast<SoupCookie*>(l->data);
                    if(sc && soup_cookie_get_name(sc) && c->name == soup_cookie_get_name(sc)) {
                        matches.push_back(soup_cookie_copy(sc));
                    }
                }
                g_list_free_full(list, reinterpret_cast<GDestroyNotify>(soup_cookie_free));
                if(matches.empty()) {
                    if(c->cb) c->cb(std::nullopt);
                    return;
                }
                struct DelState {
                    size_t remaining;
                    std::function<void(std::optional<std::string>)> cb;
                };
                auto* state = new DelState{matches.size(), std::move(c->cb)};
                for(SoupCookie* sc : matches) {
                    webkit_cookie_manager_delete_cookie(
                        WEBKIT_COOKIE_MANAGER(source), sc, nullptr,
                        [](GObject* s, GAsyncResult* r, gpointer ud) {
                            auto* st = static_cast<DelState*>(ud);
                            GError* derr = nullptr;
                            webkit_cookie_manager_delete_cookie_finish(WEBKIT_COOKIE_MANAGER(s), r, &derr);
                            if(derr) g_error_free(derr);
                            if(--st->remaining == 0) {
                                auto done = std::move(st->cb);
                                delete st;
                                if(done) done(std::nullopt);
                            }
                        },
                        state);
                    soup_cookie_free(sc);
                }
            },
            ctx);
    };

    bridge.apply_dnr_filter = [weak_factory](
        const std::string& filter_id,
        const std::string& webkit_json_rules,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        WebKitUserContentFilterStore* store = impl->sync_dnr_filter_store();
        UNIQUE_PTR(GBytes, g_bytes_unref) bytes(
            g_bytes_new(webkit_json_rules.data(), webkit_json_rules.size()));

        struct Ctx {
            std::weak_ptr<WebExtensionWebViewFactory> weak_factory;
            std::string filter_id;
            std::function<void(std::optional<std::string>)> cb;
        };
        auto* ctx = new Ctx{weak_factory, filter_id, std::move(completion)};
        webkit_user_content_filter_store_save(
            store, filter_id.c_str(), bytes.get(), nullptr,
            [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Ctx> c(static_cast<Ctx*>(user_data));
                GError* err = nullptr;
                WebKitUserContentFilter* filter = webkit_user_content_filter_store_save_finish(
                    WEBKIT_USER_CONTENT_FILTER_STORE(source), res, &err);
                if(err || !filter) {
                    const std::string msg = (err && err->message)
                        ? err->message
                        : "Failed to compile DNR content filter";
                    orion::log_warning("WebExtensions DNR: filter %s compile failed: %s",
                        c->filter_id.c_str(), msg.c_str());
                    if(err) g_error_free(err);
                    if(c->cb) c->cb(msg);
                    return;
                }
                if(auto f = c->weak_factory.lock()) {
                    auto* fi = static_cast<WebExtensionWebViewFactoryImpl*>(f.get());
                    if(auto old = fi->m_dnr_filters.find(c->filter_id); old != fi->m_dnr_filters.end()) {
                        if(old->second) webkit_user_content_filter_unref(old->second);
                    }
                    fi->m_dnr_filters[c->filter_id] = filter;
                    for(auto it = fi->m_orion_webkit_webviews.begin();
                        it != fi->m_orion_webkit_webviews.end();) {
                        auto obj = it->lock();
                        if(!obj) {
                            it = fi->m_orion_webkit_webviews.erase(it);
                            continue;
                        }
                        WebKitUserContentManager* ucm =
                            webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(obj.get()));
                        if(ucm) {
                            webkit_user_content_manager_remove_filter_by_id(ucm, c->filter_id.c_str());
                            webkit_user_content_manager_add_filter(ucm, filter);
                        }
                        ++it;
                    }
                } else {
                    webkit_user_content_filter_unref(filter);
                }
                if(c->cb) c->cb(std::nullopt);
            },
            ctx);
    };

    bridge.remove_dnr_filter = [weak_factory](const std::string& filter_id) {
        auto factory = weak_factory.lock();
        if(!factory) return;
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        if(auto it = impl->m_dnr_filters.find(filter_id); it != impl->m_dnr_filters.end()) {
            if(it->second) webkit_user_content_filter_unref(it->second);
            impl->m_dnr_filters.erase(it);
        }
        for(auto it = impl->m_orion_webkit_webviews.begin();
            it != impl->m_orion_webkit_webviews.end();) {
            auto obj = it->lock();
            if(!obj) {
                it = impl->m_orion_webkit_webviews.erase(it);
                continue;
            }
            WebKitUserContentManager* ucm =
                webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(obj.get()));
            if(ucm) {
                webkit_user_content_manager_remove_filter_by_id(ucm, filter_id.c_str());
            }
            ++it;
        }
        if(impl->m_dnr_filter_store) {
            webkit_user_content_filter_store_remove(
                impl->m_dnr_filter_store.get(), filter_id.c_str(), nullptr, nullptr, nullptr);
        }
    };

    bridge.open_side_panel = [weak_factory, pid, pmode](
        const std::string& extension_id,
        const std::string& title,
        const std::string& uri,
        std::optional<int64_t> tab_id,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        MainWindow* win = nullptr;
        if(tab_id.has_value()) {
            win = find_tab_content_by_id(pid, pmode, *tab_id).first;
        }
        if(!win) {
            win = find_active_or_first_main_window(pid, pmode);
        }
        if(!win) {
            if(completion) completion(std::string("No browser window available for side panel"));
            return;
        }
        AdwOverlaySplitView* split = main_window_get_js_sidebar_split_view(win);
        GtkWidget* sidebar_widget = split ? adw_overlay_split_view_get_sidebar(split) : nullptr;
        if(!split || !sidebar_widget || !APP_IS_JS_SIDEBAR(sidebar_widget)) {
            if(completion) completion(std::string("Sidebar container unavailable"));
            return;
        }

        const orion::ExtensionId ext_id(extension_id);
        auto it = impl->m_side_panel_web_views.find(ext_id);
        WebKitWebView* panel_wv = nullptr;
        if(it != impl->m_side_panel_web_views.end() && it->second) {
            panel_wv = WEBKIT_WEB_VIEW(it->second.get());
            const char* cur = webkit_web_view_get_uri(panel_wv);
            if(!cur || uri != cur) {
                webkit_web_view_load_uri(panel_wv, uri.c_str());
            }
        } else {
            WebViewRef wv = impl->sync_web_view_common(nullptr, /*is_background_view=*/false);
            if(!wv) {
                if(completion) completion(std::string("Failed to create side panel view"));
                return;
            }
            panel_wv = WEBKIT_WEB_VIEW(wv.get());
            g_object_set_data(
                G_OBJECT(panel_wv),
                "orion-extension-view-kind",
                const_cast<char*>("side_panel"));
            webkit_web_view_load_uri(panel_wv, uri.c_str());
            impl->m_side_panel_web_views[ext_id] = std::move(wv);
        }

        js_sidebar_show_extension_panel(
            APP_JS_SIDEBAR(sidebar_widget),
            extension_id.c_str(),
            title.c_str(),
            GTK_WIDGET(panel_wv));
        adw_overlay_split_view_set_show_sidebar(split, TRUE);
        if(completion) completion(std::nullopt);
    };

    bridge.close_side_panel = [weak_factory, pid, pmode](const std::string& extension_id) {
        for(MainWindow* win : matching_main_windows(pid, pmode)) {
            AdwOverlaySplitView* split = main_window_get_js_sidebar_split_view(win);
            GtkWidget* sidebar_widget = split ? adw_overlay_split_view_get_sidebar(split) : nullptr;
            if(split && sidebar_widget && APP_IS_JS_SIDEBAR(sidebar_widget)) {
                JsSidebar* sb = APP_JS_SIDEBAR(sidebar_widget);
                const char* active_id = js_sidebar_get_active_extension_id(sb);
                if(active_id && extension_id == active_id) {
                    js_sidebar_clear_extension_panel(sb, extension_id.c_str());
                    adw_overlay_split_view_set_show_sidebar(split, FALSE);
                }
            }
        }
        if(auto factory = weak_factory.lock()) {
            auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
            impl->m_side_panel_web_views.erase(orion::ExtensionId(extension_id));
        }
    };

    bridge.create_offscreen_document = [weak_factory](
        const std::string& extension_id,
        const std::string& uri,
        const std::vector<std::string>& /*reasons*/,
        const std::string& /*justification*/,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        const orion::ExtensionId ext_id(extension_id);
        if(impl->m_offscreen_web_views.contains(ext_id)) {
            if(completion) completion(std::string("Only a single offscreen document may be created."));
            return;
        }
        WebViewRef wv = impl->sync_web_view_common(nullptr, /*is_background_view=*/true);
        if(!wv) {
            if(completion) completion(std::string("Failed to create offscreen document"));
            return;
        }
        g_object_set_data(
            G_OBJECT(wv.get()),
            "orion-extension-view-kind",
            const_cast<char*>("offscreen"));
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(wv.get()), uri.c_str());
        impl->m_offscreen_web_views[ext_id] = std::move(wv);
        if(completion) completion(std::nullopt);
    };

    bridge.close_offscreen_document = [weak_factory](
        const std::string& extension_id,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::string("Factory unavailable"));
            return;
        }
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        const orion::ExtensionId ext_id(extension_id);
        auto it = impl->m_offscreen_web_views.find(ext_id);
        if(it == impl->m_offscreen_web_views.end()) {
            if(completion) completion(std::string("No current offscreen document."));
            return;
        }
        impl->m_offscreen_web_views.erase(it);
        if(completion) completion(std::nullopt);
    };

    bridge.has_offscreen_document = [weak_factory](const std::string& extension_id) -> bool {
        auto factory = weak_factory.lock();
        if(!factory) return false;
        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        return impl->m_offscreen_web_views.contains(orion::ExtensionId(extension_id));
    };

    bridge.request_permissions = [pid, pmode](
        const std::string& /*extension_id*/,
        const std::string& extension_name,
        const std::vector<std::string>& permissions,
        const std::vector<std::string>& origins,
        std::function<void(bool)> completion)
    {
        MainWindow* win = find_active_or_first_main_window(pid, pmode);
        if(!win) {
            if(completion) completion(false);
            return;
        }
        orion::gtk::show_extension_permission_prompt(
            GTK_WIDGET(win),
            extension_name,
            permissions,
            origins,
            std::move(completion));
    };

    bridge.start_download = [pid](
        const std::string& url,
        const std::optional<std::string>& filename,
        bool /*save_as*/,
        std::function<void(std::optional<int64_t>, std::optional<std::string>)> completion)
    {
        orion::Uri parsed = orion::Uri::parse_strict(url.c_str());
        if(parsed.known_scheme() != orion::Uri::Scheme::http
            && parsed.known_scheme() != orion::Uri::Scheme::https) {
            if(completion) completion(std::nullopt, std::string("Unsupported download URL scheme"));
            return;
        }
        orion::CreateDownloadQuery query{};
        query.timestamp = orion::tm::unix_time_utc64_now();
        query.operation_state = orion::DownloadOperationState::downloading;
        query.origin_uri = url;
        query.profile_id = pid;
        if(filename.has_value() && !filename->empty()) {
            query.name = orion::sanitize_download_filename(*filename);
        }

        global_core_api->create_download(
            query,
            [pid, url, filename, completion = std::move(completion)](
                orion::CreateDownloadReply reply) mutable {
                if(reply.err) {
                    if(completion) completion(std::nullopt, reply.err.message());
                    return;
                }
                const orion::DownloadId download_id = reply.id;
                std::shared_ptr<orion::Downloader> downloader = global_core_api->create_downloader();
                if(!downloader) {
                    if(completion) completion(std::nullopt, std::string("Downloader unavailable"));
                    return;
                }
                struct ProgressState {
                    size_t received = 0;
                    size_t total = 0;
                };
                auto progress = std::make_shared<ProgressState>();
                downloader->set_uri(url);
                downloader->set_progress_cb([progress](const orion::Downloader::Progress& p) {
                    progress->received = p.total_received;
                    progress->total = p.content_length;
                });
                downloader->set_finished_cb([download_id, progress](orion::Error err) {
                    auto* id_ptr = new orion::DownloadId(download_id);
                    g_idle_add_full(
                        G_PRIORITY_DEFAULT,
                        [](gpointer ud) -> gboolean {
                            auto* idp = static_cast<orion::DownloadId*>(ud);
                            if(OrionApp* app = ORION_APP(g_application_get_default())) {
                                orion_app_remove_download_for_id(app, *idp);
                            }
                            return G_SOURCE_REMOVE;
                        },
                        id_ptr,
                        [](gpointer ud) { delete static_cast<orion::DownloadId*>(ud); });

                    orion::UpdateDownloadQuery upd{};
                    upd.id = download_id;
                    upd.update_operation_state = true;
                    upd.operation_state = err
                        ? (err.code() == orion::ErrorCode::cancelled
                            ? orion::DownloadOperationState::cancelled
                            : orion::DownloadOperationState::failed)
                        : orion::DownloadOperationState::finished;
                    upd.update_current_size = true;
                    upd.current_size = progress->received;
                    upd.update_total_size = true;
                    upd.total_size = std::max(progress->total, progress->received);
                    global_core_api->update_downloads({upd}, [](orion::Error){});
                });

                auto start_to_dest = [download_id, pid, downloader](const std::string& rec_name) {
                    orion::get_download_destination(
                        pid,
                        rec_name,
                        [download_id, downloader](bool ok, std::filesystem::path target) {
                            if(!ok) {
                                downloader->cancel();
                                return;
                            }
                            downloader->set_overwrite_existing(true);
                            downloader->set_target_path(target);
                            orion::UpdateDownloadQuery upd{};
                            upd.id = download_id;
                            upd.update_name = true;
                            upd.name = target.filename().string();
                            upd.update_path = true;
                            upd.path = target.parent_path().string();
                            global_core_api->update_downloads({upd}, [](orion::Error){});
                        });
                };

                if(filename.has_value() && !filename->empty()) {
                    const std::string explicit_name = orion::sanitize_download_filename(*filename);
                    downloader->set_recommended_filename_cb(
                        [start_to_dest, explicit_name](const std::string&) {
                            start_to_dest(explicit_name);
                        });
                } else {
                    downloader->set_recommended_filename_cb(start_to_dest);
                }

                downloader->start_download();
                if(OrionApp* app = ORION_APP(g_application_get_default())) {
                    orion_app_add_download_with_id(app, downloader, download_id);
                }
                if(completion) completion(download_id.value, std::nullopt);
            });
    };

    bridge.open_download = [](int64_t download_id) -> bool {
        if(!global_core_api || download_id <= 0) return false;
        global_core_api->get_downloads({orion::DownloadId(download_id)}, [](orion::GetDownloadsReply reply) {
            if(reply.err || reply.downloads.empty()) return;
            const auto& dl = reply.downloads.front();
            if(dl.operation_state == orion::DownloadOperationState::finished) {
                std::filesystem::path path = std::filesystem::path(dl.path) / dl.name;
                UNIQUE_PTR(GFile, g_object_unref) file(g_file_new_for_path(path.c_str()));
                UNIQUE_PTR(GtkFileLauncher, g_object_unref) launcher(gtk_file_launcher_new(file.get()));
                gtk_file_launcher_launch(launcher.get(), nullptr, nullptr, nullptr, nullptr);
            } else if(dl.operation_state == orion::DownloadOperationState::downloading) {
                if(OrionApp* app = ORION_APP(g_application_get_default())) {
                    orion_app_schedule_download_for_opening(app, dl.id);
                }
            }
        });
        return true;
    };

    bridge.show_download = [](int64_t download_id) -> bool {
        if(!global_core_api || download_id <= 0) return false;
        global_core_api->get_downloads({orion::DownloadId(download_id)}, [](orion::GetDownloadsReply reply) {
            if(reply.err || reply.downloads.empty()) return;
            const auto& dl = reply.downloads.front();
            std::filesystem::path path = std::filesystem::path(dl.path) / dl.name;
            std::error_code ec;
            if(std::filesystem::exists(path, ec) && !ec) {
                UNIQUE_PTR(GFile, g_object_unref) file(g_file_new_for_path(path.c_str()));
                UNIQUE_PTR(GtkFileLauncher, g_object_unref) launcher(gtk_file_launcher_new(file.get()));
                gtk_file_launcher_open_containing_folder(launcher.get(), nullptr, nullptr, nullptr, nullptr);
            } else if(std::filesystem::is_directory(path.parent_path(), ec) && !ec) {
                UNIQUE_PTR(GFile, g_object_unref) file(g_file_new_for_path(path.parent_path().c_str()));
                UNIQUE_PTR(GtkFileLauncher, g_object_unref) launcher(gtk_file_launcher_new(file.get()));
                gtk_file_launcher_launch(launcher.get(), nullptr, nullptr, nullptr, nullptr);
            }
        });
        return true;
    };

    bridge.show_default_download_folder = []() -> bool {
        const gchar* path = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
        if(!path || !*path) return false;
        UNIQUE_PTR(GFile, g_object_unref) file(g_file_new_for_path(path));
        UNIQUE_PTR(GtkFileLauncher, g_object_unref) launcher(gtk_file_launcher_new(file.get()));
        gtk_file_launcher_launch(launcher.get(), nullptr, nullptr, nullptr, nullptr);
        return true;
    };

    bridge.cancel_download = [](int64_t download_id) -> bool {
        OrionApp* app = ORION_APP(g_application_get_default());
        if(!app || download_id <= 0) return false;
        const orion::DownloadId id(download_id);
        auto dl = orion_app_get_downloader_for_id(app, id);
        if(auto* downloader = std::get_if<std::shared_ptr<orion::Downloader>>(&dl)) {
            (*downloader)->cancel();
            return true;
        }
        if(auto* wk_weak = std::get_if<orion::gtk::WeakRefWrapper>(&dl)) {
            if(auto wk_strong = wk_weak->lock()) {
                webkit_download_cancel(WEBKIT_DOWNLOAD(wk_strong.get()));
                return true;
            }
        }
        return false;
    };

    bridge.launch_web_auth_flow = [weak_factory, pid, pmode](
        const std::string& url,
        bool interactive,
        const std::string& redirect_prefix,
        std::function<void(std::optional<std::string>, std::optional<std::string>)> completion)
    {
        auto factory = weak_factory.lock();
        if(!factory) {
            if(completion) completion(std::nullopt, std::string("Factory unavailable"));
            return;
        }
        orion::Uri parsed = orion::Uri::parse_strict(url.c_str());
        const bool is_https = parsed.known_scheme() == orion::Uri::Scheme::https;
        const bool is_loopback_http = parsed.known_scheme() == orion::Uri::Scheme::http
            && (parsed.authority() == "localhost"
                || parsed.authority().starts_with("localhost:")
                || parsed.authority() == "127.0.0.1"
                || parsed.authority().starts_with("127.0.0.1:"));
        if(!is_https && !is_loopback_http) {
            if(completion) completion(std::nullopt, std::string("Auth URL must use https://"));
            return;
        }

        auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(factory.get());
        WebKitNetworkSession* session = impl->sync_network_session();
        WebKitWebView* auth_wv = WEBKIT_WEB_VIEW(g_object_new(
            WEBKIT_TYPE_WEB_VIEW,
            "network-session", session,
            nullptr));

        GtkWindow* popup = GTK_WINDOW(gtk_window_new());
        gtk_window_set_title(popup, "Sign In");
        gtk_window_set_default_size(popup, 540, 680);
        gtk_window_set_destroy_with_parent(popup, TRUE);
        if(MainWindow* parent_win = find_active_or_first_main_window(pid, pmode)) {
            gtk_window_set_transient_for(popup, GTK_WINDOW(parent_win));
        }
        gtk_window_set_child(popup, GTK_WIDGET(auth_wv));

        struct AuthFlowState {
            std::string redirect_prefix;
            std::function<void(std::optional<std::string>, std::optional<std::string>)> cb;
            orion::gtk::WeakRefWrapper window_weak;
            guint timeout_id = 0;
            bool settled = false;

            void settle(std::optional<std::string> redirect_url, std::optional<std::string> error) {
                if(settled) return;
                settled = true;
                if(timeout_id != 0) {
                    g_source_remove(timeout_id);
                    timeout_id = 0;
                }
                auto callback = std::move(cb);
                if(auto win = window_weak.lock()) {
                    gtk_window_destroy(GTK_WINDOW(win.get()));
                }
                if(callback) callback(std::move(redirect_url), std::move(error));
            }
        };

        auto state = std::make_shared<AuthFlowState>();
        state->redirect_prefix = redirect_prefix;
        state->cb = std::move(completion);
        state->window_weak = orion::gtk::WeakRefWrapper(G_OBJECT(popup));

        auto* policy_state = new std::shared_ptr<AuthFlowState>(state);
        g_signal_connect_data(
            auth_wv,
            "decide-policy",
            G_CALLBACK(+[](WebKitWebView* /*wv*/, WebKitPolicyDecision* decision, WebKitPolicyDecisionType type, gpointer ud) -> gboolean {
                auto& st = *static_cast<std::shared_ptr<AuthFlowState>*>(ud);
                if(st->settled || type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
                    return FALSE;
                }
                WebKitNavigationAction* action = webkit_navigation_policy_decision_get_navigation_action(
                    WEBKIT_NAVIGATION_POLICY_DECISION(decision));
                WebKitURIRequest* req = action ? webkit_navigation_action_get_request(action) : nullptr;
                const char* req_uri = req ? webkit_uri_request_get_uri(req) : nullptr;
                if(req_uri && !st->redirect_prefix.empty()
                    && std::string_view(req_uri).starts_with(st->redirect_prefix)) {
                    webkit_policy_decision_ignore(decision);
                    st->settle(std::string(req_uri), std::nullopt);
                    return TRUE;
                }
                return FALSE;
            }),
            policy_state,
            [](gpointer ud, GClosure*) { delete static_cast<std::shared_ptr<AuthFlowState>*>(ud); },
            G_CONNECT_DEFAULT);

        auto* uri_state = new std::shared_ptr<AuthFlowState>(state);
        g_signal_connect_data(
            auth_wv,
            "notify::uri",
            G_CALLBACK(+[](WebKitWebView* wv, GParamSpec*, gpointer ud) {
                auto& st = *static_cast<std::shared_ptr<AuthFlowState>*>(ud);
                if(st->settled || st->redirect_prefix.empty()) return;
                const char* cur = webkit_web_view_get_uri(wv);
                if(cur && std::string_view(cur).starts_with(st->redirect_prefix)) {
                    st->settle(std::string(cur), std::nullopt);
                }
            }),
            uri_state,
            [](gpointer ud, GClosure*) { delete static_cast<std::shared_ptr<AuthFlowState>*>(ud); },
            G_CONNECT_DEFAULT);

        auto* close_state = new std::shared_ptr<AuthFlowState>(state);
        g_signal_connect_data(
            popup,
            "close-request",
            G_CALLBACK(+[](GtkWindow*, gpointer ud) -> gboolean {
                auto& st = *static_cast<std::shared_ptr<AuthFlowState>*>(ud);
                if(!st->settled) {
                    st->settle(std::nullopt, std::string("The user did not approve access."));
                }
                return FALSE;
            }),
            close_state,
            [](gpointer ud, GClosure*) { delete static_cast<std::shared_ptr<AuthFlowState>*>(ud); },
            G_CONNECT_DEFAULT);

        if(!interactive) {
            auto* load_state = new std::shared_ptr<AuthFlowState>(state);
            g_signal_connect_data(
                auth_wv,
                "load-changed",
                G_CALLBACK(+[](WebKitWebView*, WebKitLoadEvent ev, gpointer ud) {
                    auto& st = *static_cast<std::shared_ptr<AuthFlowState>*>(ud);
                    if(!st->settled && ev == WEBKIT_LOAD_FINISHED) {
                        st->settle(std::nullopt, std::string("User interaction required."));
                    }
                }),
                load_state,
                [](gpointer ud, GClosure*) { delete static_cast<std::shared_ptr<AuthFlowState>*>(ud); },
                G_CONNECT_DEFAULT);

            auto* timeout_state = new std::shared_ptr<AuthFlowState>(state);
            state->timeout_id = g_timeout_add_seconds_full(
                G_PRIORITY_DEFAULT,
                10,
                +[](gpointer ud) -> gboolean {
                    auto& st = *static_cast<std::shared_ptr<AuthFlowState>*>(ud);
                    st->timeout_id = 0;
                    if(!st->settled) {
                        st->settle(std::nullopt, std::string("User interaction required."));
                    }
                    return G_SOURCE_REMOVE;
                },
                timeout_state,
                [](gpointer ud) { delete static_cast<std::shared_ptr<AuthFlowState>*>(ud); });
        } else {
            gtk_window_present(popup);
        }

        webkit_web_view_load_uri(auth_wv, url.c_str());
    };

    runtime->set_platform_bridge(std::move(bridge));
}

void
WebExtensionWebViewFactoryImpl::update_background_pages(const WebExtensionBackgroundPagesChange& change)
{
    for(const orion::ExtensionId& extension_id : change.deleted) {
        m_background_web_views.erase(extension_id);
        m_offscreen_web_views.erase(extension_id);
        m_side_panel_web_views.erase(extension_id);
    }
    for(const WebExtensionBackgroundPage& background_page : change.created) {
        WebViewRef web_view = sync_web_view_common(nullptr, /*is_background_view=*/true);
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(web_view.get()), background_page.uri.c_str());
        m_background_web_views[background_page.extension_id] = std::move(web_view);
        orion::log_debug(
            "WebExtensionWebView> Started background page/worker for extension {%s} in profile %lld",
            background_page.extension_id.value.c_str(),
            profile_id().value
        );
    }
}

static void
forbidden_response(WebKitURISchemeRequest* request)
{
    static constexpr char kNotFoundBody[] = "403 Forbidden\n";
    UNIQUE_PTR(GInputStream, g_object_unref) stream(g_memory_input_stream_new_from_data(kNotFoundBody, sizeof(kNotFoundBody) - 1, nullptr));
    UNIQUE_PTR(WebKitURISchemeResponse, g_object_unref) response(webkit_uri_scheme_response_new(stream.get(), sizeof(kNotFoundBody) - 1));
    webkit_uri_scheme_response_set_status(response.get(), 403, "Forbidden");
    webkit_uri_scheme_response_set_content_type(response.get(), "text/plain");
    webkit_uri_scheme_request_finish_with_response(request, response.get());
}

static void
not_found_response(WebKitURISchemeRequest* request)
{
    static constexpr char kNotFoundBody[] = "404 Not Found\n";
    UNIQUE_PTR(GInputStream, g_object_unref) stream(g_memory_input_stream_new_from_data(kNotFoundBody, sizeof(kNotFoundBody) - 1, nullptr));
    UNIQUE_PTR(WebKitURISchemeResponse, g_object_unref) response(webkit_uri_scheme_response_new(stream.get(), sizeof(kNotFoundBody) - 1));
    webkit_uri_scheme_response_set_status(response.get(), 404, "Not Found");
    webkit_uri_scheme_response_set_content_type(response.get(), "text/plain");
    webkit_uri_scheme_request_finish_with_response(request, response.get());
}

static std::string
ascii_lower(std::string_view input)
{
    std::string out(input);
    for(char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

static std::string
serialize_uri_origin(const char* uri_str)
{
    if(!uri_str || !*uri_str) {
        return {};
    }
    if(g_ascii_strcasecmp(uri_str, "null") == 0) {
        return "opaque://";
    }

    UNIQUE_PTR(WebKitSecurityOrigin, webkit_security_origin_unref) origin(
        webkit_security_origin_new_for_uri(uri_str)
    );
    if(origin) {
        const gchar* proto = webkit_security_origin_get_protocol(origin.get());
        const gchar* host = webkit_security_origin_get_host(origin.get());
        const guint16 port = webkit_security_origin_get_port(origin.get());
        if(proto && *proto && host && *host) {
            std::string proto_s = ascii_lower(proto);
            std::string host_s = ascii_lower(host);
            std::string result = proto_s + "://" + host_s;
            if(port > 0
                && !((proto_s == "http" && port == 80) || (proto_s == "https" && port == 443))) {
                result += ":" + std::to_string(port);
            }
            return result;
        }
    }

    UNIQUE_PTR(GUri, g_uri_unref) parsed(g_uri_parse(uri_str, G_URI_FLAGS_NONE, nullptr));
    if(parsed) {
        const char* scheme = g_uri_get_scheme(parsed.get());
        const char* host = g_uri_get_host(parsed.get());
        const gint port = g_uri_get_port(parsed.get());
        if(scheme && *scheme) {
            std::string scheme_s = ascii_lower(scheme);
            if(host && *host) {
                std::string host_s = ascii_lower(host);
                std::string result = scheme_s + "://" + host_s;
                if(port > 0
                    && !((scheme_s == "http" && port == 80) || (scheme_s == "https" && port == 443))) {
                    result += ":" + std::to_string(port);
                }
                return result;
            }
            // Hostless schemes (file://, data:, about:, blob:) MUST produce a non-empty origin
            // so they never appear as an uninitialized browser navigation.
            return scheme_s + "://";
        }
    }

    return "opaque://";
}

static WebExtensionRequestSecurityOrigin
request_security_origin(WebKitURISchemeRequest* request)
{
    WebKitWebView* web_view = webkit_uri_scheme_request_get_web_view(request);
    const gchar* req_uri = webkit_uri_scheme_request_get_uri(request);

    std::string web_view_origin_serialized;
    if(web_view) {
        // Prefer the last committed URI recorded on WEBKIT_LOAD_COMMITTED so a main-frame
        // navigation from https://evil.com -> chrome-extension://... cannot spoof its own origin
        // via WebKit's provisional URI.
        const char* committed_uri = static_cast<const char*>(
            g_object_get_data(G_OBJECT(web_view), "orion-committed-uri"));
        if(committed_uri && *committed_uri) {
            web_view_origin_serialized = serialize_uri_origin(committed_uri);
        } else {
            const gchar* web_view_uri = webkit_web_view_get_uri(web_view);
            if(web_view_uri && *web_view_uri
                && (!req_uri || std::strcmp(web_view_uri, req_uri) != 0)) {
                web_view_origin_serialized = serialize_uri_origin(web_view_uri);
            } else {
                const char* opener_uri = static_cast<const char*>(
                    g_object_get_data(G_OBJECT(web_view), "orion-opener-uri"));
                if(opener_uri && *opener_uri) {
                    web_view_origin_serialized = serialize_uri_origin(opener_uri);
                }
            }
        }
    }

    if(web_view_origin_serialized.empty()) {
        if(SoupMessageHeaders* hdrs = webkit_uri_scheme_request_get_http_headers(request)) {
            if(const char* origin_hdr = soup_message_headers_get_one(hdrs, "Origin");
               origin_hdr && *origin_hdr) {
                web_view_origin_serialized = serialize_uri_origin(origin_hdr);
            } else if(const char* referer_hdr = soup_message_headers_get_one(hdrs, "Referer");
                      referer_hdr && *referer_hdr) {
                web_view_origin_serialized = serialize_uri_origin(referer_hdr);
            }
        }
    }

    const std::string request_origin_serialized = serialize_uri_origin(req_uri);

    return {
        .request_host = request_origin_serialized,
        .web_view_host = web_view_origin_serialized,
    };
}

static WebExtensionHttpHeaders
request_headers(WebKitURISchemeRequest* request)
{
    WebExtensionHttpHeaders headers;
    SoupMessageHeaders* incoming_headers = webkit_uri_scheme_request_get_http_headers(request);
    if(!incoming_headers) {
        return headers;
    }

    SoupMessageHeadersIter iter;
    soup_message_headers_iter_init(&iter, incoming_headers);
    const char* name = nullptr;
    const char* value = nullptr;
    while(soup_message_headers_iter_next(&iter, &name, &value)) {
        headers.emplace_back(name, value);
    }
    return headers;
}

static std::string
header_value(const WebExtensionHttpHeaders& headers, const std::string& name)
{
    for(const auto& header : headers) {
        if(orion::str::equals_case_insensitive(header.first, name)) {
            return header.second;
        }
    }
    return "";
}

static std::optional<WebExtensionRequestBody>
request_body(WebKitURISchemeRequest* request, const WebExtensionHttpHeaders& headers)
{
    WebExtensionRequestBody body;
    body.content_type = header_value(headers, "Content-Type");
    UNIQUE_PTR(GInputStream, g_object_unref) body_stream(webkit_uri_scheme_request_get_http_body(request));
    if(!body_stream) {
        return body;
    }

    std::vector<char> chunk(8192);
    while(true) {
        gssize bytes_read = g_input_stream_read(body_stream.get(), chunk.data(), chunk.size(), nullptr, nullptr);
        if(bytes_read > 0) {
            body.content.append(chunk.data(), bytes_read);
            continue;
        }
        if(bytes_read == 0) {
            break;
        }
        orion::log_warning("WebExtensionWebView> Failed reading request body");
        return std::nullopt;
    }
    body.total_content_length = body.content.size();
    return body;
}

static std::string
mime_type_for_extension_path(const std::string& path)
{
    const size_t dot = path.rfind('.');
    if(dot == std::string::npos || dot + 1 >= path.size()) {
        return {};
    }
    std::string ext = path.substr(dot + 1);
    for(char& c : ext) {
        c = static_cast<char>(g_ascii_tolower(c));
    }
    if(ext == "js" || ext == "mjs") return "text/javascript; charset=utf-8";
    if(ext == "cjs") return "text/javascript; charset=utf-8";
    if(ext == "json" || ext == "map") return "application/json; charset=utf-8";
    if(ext == "css") return "text/css; charset=utf-8";
    if(ext == "html" || ext == "htm") return "text/html; charset=utf-8";
    if(ext == "svg") return "image/svg+xml";
    if(ext == "png") return "image/png";
    if(ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if(ext == "webp") return "image/webp";
    if(ext == "gif") return "image/gif";
    if(ext == "ico") return "image/x-icon";
    if(ext == "wasm") return "application/wasm";
    if(ext == "woff") return "font/woff";
    if(ext == "woff2") return "font/woff2";
    if(ext == "ttf") return "font/ttf";
    if(ext == "otf") return "font/otf";
    if(ext == "txt") return "text/plain; charset=utf-8";
    if(ext == "xml") return "application/xml; charset=utf-8";
    return {};
}

static void
set_extension_scheme_response_content_type(
    WebKitURISchemeRequest* request,
    WebKitURISchemeResponse* response,
    SoupMessageHeaders* headers,
    const WebExtensionSchemeResponse& scheme_response)
{
    std::string content_type = header_value(scheme_response.headers, "Content-Type");
    if(content_type.empty()) {
        content_type = scheme_response.content_type;
    }
    if(content_type.empty()) {
        const char* request_uri = webkit_uri_scheme_request_get_uri(request);
        const std::string path = request_uri
            ? orion::Uri::parse_strict(request_uri).path()
            : std::string();
        content_type = mime_type_for_extension_path(path);
        if(content_type.empty()) {
            UNIQUE_PTR(gchar, g_free) type(
                g_content_type_guess(path.c_str(), nullptr, 0, nullptr));
            if(type) {
                UNIQUE_PTR(gchar, g_free) mime_type(g_content_type_get_mime_type(type.get()));
                content_type = mime_type ? mime_type.get() : type.get();
            }
        }
    }
    if(content_type.empty()) {
        return;
    }

    webkit_uri_scheme_response_set_content_type(response, content_type.c_str());
    if(!soup_message_headers_get_one(headers, "Content-Type")) {
        soup_message_headers_append(headers, "Content-Type", content_type.c_str());
    }
}

static void
finish_extension_scheme_response(WebKitURISchemeRequest* request, const WebExtensionSchemeResponse& scheme_response)
{
    if(scheme_response.status == WebExtensionRequestStatus::forbidden) {
        forbidden_response(request);
        return;
    }
    if(scheme_response.status == WebExtensionRequestStatus::not_found) {
        not_found_response(request);
        return;
    }
    if(scheme_response.status == WebExtensionRequestStatus::failed) {
        UNIQUE_PTR(GError, g_error_free) error(g_error_new_literal(
            g_quark_from_static_string("extension-scheme"),
            0,
            scheme_response.error_message.empty() ? "Failed to load resource" : scheme_response.error_message.c_str()
        ));
        webkit_uri_scheme_request_finish_error(request, error.get());
        return;
    }

    UNIQUE_PTR(GBytes, g_bytes_unref) bytes(g_bytes_new(scheme_response.body.data(), scheme_response.body.size()));
    UNIQUE_PTR(GInputStream, g_object_unref) stream(g_memory_input_stream_new_from_bytes(bytes.get()));
    UNIQUE_PTR(WebKitURISchemeResponse, g_object_unref) response(
        webkit_uri_scheme_response_new(stream.get(), scheme_response.body.size())
    );
    UNIQUE_PTR(SoupMessageHeaders, soup_message_headers_unref) headers(
        soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE));
    for(const auto& header : scheme_response.headers) {
        soup_message_headers_append(headers.get(), header.first.c_str(), header.second.c_str());
    }
    set_extension_scheme_response_content_type(
        request, response.get(), headers.get(), scheme_response);
    webkit_uri_scheme_response_set_http_headers(response.get(), headers.release());
    webkit_uri_scheme_response_set_status(
        response.get(),
        scheme_response.http_status_code,
        scheme_response.reason_phrase.c_str()
    );
    webkit_uri_scheme_request_finish_with_response(request, response.get());
}

static void
on_extension_scheme_request(WebKitURISchemeRequest* request, const WebExtensionSchemeRequestHandler& handler)
{
    WebExtensionHttpHeaders headers = request_headers(request);
    std::optional<WebExtensionRequestBody> body = request_body(request, headers);
    if(!body) {
        UNIQUE_PTR(GError, g_error_free) error(g_error_new_literal(
            g_quark_from_static_string("extension-scheme"),
            0,
            "Failed to read request body"
        ));
        webkit_uri_scheme_request_finish_error(request, error.get());
        return;
    }
    const gchar* method = webkit_uri_scheme_request_get_http_method(request);
    orion::gtk::WeakRefWrapper request_weak(request);
    handler(
        {
            .uri = webkit_uri_scheme_request_get_uri(request),
            .security_origin = request_security_origin(request),
            .method = method ? method : "GET",
            .headers = std::move(headers),
            .body = std::move(*body),
        },
        [request_weak = std::move(request_weak)](WebExtensionSchemeResponse response) {
            auto request_ref = request_weak.lock();
            if(!request_ref) {
                return;
            }
            finish_extension_scheme_response(
                WEBKIT_URI_SCHEME_REQUEST(request_ref.get()),
                response
            );
        }
    );
}

void
WebExtensionWebViewFactoryImpl::on_gresource_font_scheme_request(WebKitURISchemeRequest* request)
{
    const gchar *path = webkit_uri_scheme_request_get_path(request);
    
    bool is_allowed = false;
    if(0 == g_strcmp0(path, "/OpenDyslexic3-Regular.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Charter-Bold-Italic.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Charter-Bold.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Charter-Italic.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Charter-Regular.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Gelasio-Italic-VariableFont_wght.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Gelasio-VariableFont_wght.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/LiberationSerif-BoldItalic.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/LiberationSerif-Bold.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/LiberationSerif-Italic.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/LiberationSerif-Regular.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Merriweather-Italic-VariableFont_opsz,wdth,wght.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Merriweather-VariableFont_opsz,wdth,wght.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/texgyrepagella-bolditalic.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/texgyrepagella-bold.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/texgyrepagella-italic.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/texgyrepagella-regular.otf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Vollkorn-Italic-VariableFont_wght.ttf")) {
        is_allowed = true;
    } else if(0 == g_strcmp0(path, "/Vollkorn-VariableFont_wght.ttf")) {
        is_allowed = true;
    }

    if(!is_allowed)
    {
        GError* error = g_error_new(G_FILE_ERROR, G_FILE_ERROR_ACCES, "Access denied to internal resource");
        orion::log_error("invalid gresource font path: %s", path);
        webkit_uri_scheme_request_finish_error(request, error);
        g_error_free(error);
        return;
    }

    std::string complete_path = std::string(GRESOURCE_PREFIX "/fonts") + path;
    
    GError* err = NULL;
    gsize size;
    
    if(g_resources_get_info(complete_path.c_str(), G_RESOURCE_LOOKUP_FLAGS_NONE, &size, NULL, &err))
    {
        GInputStream *stream = g_resources_open_stream(complete_path.c_str(), G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
        
        //TODO: dynamic mime type?
        webkit_uri_scheme_request_finish(request, stream, size, "font/ttf");
        g_object_unref(stream);
    }
    else
    {
        webkit_uri_scheme_request_finish_error(request, err);
        g_error_free(err);
    }
}

using MemoryPressureSettingsPtr =
    UNIQUE_PTR(WebKitMemoryPressureSettings, webkit_memory_pressure_settings_free);

namespace {

// ============================================================================
// Inline PDF Viewer (orion://pdf/) backed by dlopen("libpoppler-glib.so.8")
// ============================================================================

struct PopplerDocumentOpaque;
struct PopplerPageOpaque;

struct PopplerApi {
    using DocNewFromBytesFn = PopplerDocumentOpaque* (*)(GBytes*, const char*, GError**);
    using DocGetNPagesFn = int (*)(PopplerDocumentOpaque*);
    using DocGetPageFn = PopplerPageOpaque* (*)(PopplerDocumentOpaque*, int);
    using DocGetTitleFn = char* (*)(PopplerDocumentOpaque*);
    using PageGetSizeFn = void (*)(PopplerPageOpaque*, double*, double*);
    using PageRenderFn = void (*)(PopplerPageOpaque*, cairo_t*);
    using PageGetTextFn = char* (*)(PopplerPageOpaque*);

    void* handle = nullptr;
    DocNewFromBytesFn document_new_from_bytes = nullptr;
    DocGetNPagesFn document_get_n_pages = nullptr;
    DocGetPageFn document_get_page = nullptr;
    DocGetTitleFn document_get_title = nullptr;
    PageGetSizeFn page_get_size = nullptr;
    PageRenderFn page_render = nullptr;
    PageGetTextFn page_get_text = nullptr;
    bool available = false;

    template <typename FnT>
    static bool load_sym(void* lib, const char* name, FnT& out) {
        void* sym = dlsym(lib, name);
        if (!sym) return false;
        std::memcpy(&out, &sym, sizeof(out));
        return true;
    }

    PopplerApi() {
        handle = dlopen("libpoppler-glib.so.8", RTLD_LAZY | RTLD_LOCAL);
        if (!handle) {
            handle = dlopen("libpoppler-glib.so", RTLD_LAZY | RTLD_LOCAL);
        }
        if (!handle) {
            orion::log_warning("orion://pdf: libpoppler-glib not found; inline PDF rendering unavailable");
            return;
        }
        available =
            load_sym(handle, "poppler_document_new_from_bytes", document_new_from_bytes) &&
            load_sym(handle, "poppler_document_get_n_pages", document_get_n_pages) &&
            load_sym(handle, "poppler_document_get_page", document_get_page) &&
            load_sym(handle, "poppler_document_get_title", document_get_title) &&
            load_sym(handle, "poppler_page_get_size", page_get_size) &&
            load_sym(handle, "poppler_page_render", page_render) &&
            load_sym(handle, "poppler_page_get_text", page_get_text);
        if (!available) {
            orion::log_warning("orion://pdf: required libpoppler-glib symbols missing");
        }
    }
};

const PopplerApi&
poppler_api()
{
    static PopplerApi api;
    return api;
}

struct CachedPdfDoc {
    std::string src_url;
    std::string filename;
    std::string title;
    GBytes* raw_bytes = nullptr;
    PopplerDocumentOpaque* poppler_doc = nullptr;
    std::vector<std::pair<double, double>> page_sizes;
    std::mutex render_mutex;
    uint64_t last_used = 0;

    ~CachedPdfDoc() {
        if (poppler_doc) g_object_unref(G_OBJECT(poppler_doc));
        if (raw_bytes) g_bytes_unref(raw_bytes);
    }
};

class PdfDocCache {
public:
    std::shared_ptr<CachedPdfDoc> get(const std::string& url) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_docs.find(url);
        if (it == m_docs.end()) return nullptr;
        it->second->last_used = ++m_clock;
        return it->second;
    }

    void put(const std::string& url, std::shared_ptr<CachedPdfDoc> doc) {
        std::lock_guard<std::mutex> lock(m_mutex);
        doc->last_used = ++m_clock;
        m_docs[url] = std::move(doc);
        constexpr size_t kMaxDocs = 8;
        while (m_docs.size() > kMaxDocs) {
            auto oldest = m_docs.begin();
            for (auto it = m_docs.begin(); it != m_docs.end(); ++it) {
                if (it->second->last_used < oldest->second->last_used) {
                    oldest = it;
                }
            }
            m_docs.erase(oldest);
        }
    }

private:
    std::mutex m_mutex;
    uint64_t m_clock = 0;
    std::unordered_map<std::string, std::shared_ptr<CachedPdfDoc>> m_docs;
};

PdfDocCache&
pdf_doc_cache()
{
    static PdfDocCache cache;
    return cache;
}

std::string
pdf_json_escape(std::string_view input)
{
    std::string out;
    out.reserve(input.size() + 8);
    out.push_back('"');
    for (unsigned char c : input) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    g_snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string
pdf_extract_filename(const std::string& url)
{
    std::string clean = url;
    if (size_t q = clean.find_first_of("?#"); q != std::string::npos) {
        clean.resize(q);
    }
    size_t slash = clean.rfind('/');
    std::string base = (slash != std::string::npos && slash + 1 < clean.size())
        ? clean.substr(slash + 1)
        : std::string("document.pdf");
    char* unescaped = g_uri_unescape_string(base.c_str(), nullptr);
    std::string result = unescaped ? std::string(unescaped) : base;
    g_free(unescaped);
    if (result.empty()) result = "document.pdf";
    return result;
}

std::unordered_map<std::string, std::string>
parse_query_params(const char* uri_str)
{
    std::unordered_map<std::string, std::string> params;
    if (!uri_str) return params;
    const char* q = std::strchr(uri_str, '?');
    if (!q || !q[1]) return params;
    std::string_view query(q + 1);
    if (size_t hash = query.find('#'); hash != std::string_view::npos) {
        query = query.substr(0, hash);
    }
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string_view pair = (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        size_t eq = pair.find('=');
        std::string key_raw = (eq == std::string_view::npos) ? std::string(pair) : std::string(pair.substr(0, eq));
        std::string val_raw = (eq == std::string_view::npos) ? std::string() : std::string(pair.substr(eq + 1));
        for (char& c : val_raw) {
            if (c == '+') c = ' ';
        }
        char* k_dec = g_uri_unescape_string(key_raw.c_str(), nullptr);
        char* v_dec = g_uri_unescape_string(val_raw.c_str(), nullptr);
        params[k_dec ? k_dec : key_raw] = v_dec ? v_dec : val_raw;
        g_free(k_dec);
        g_free(v_dec);
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return params;
}

void
pdf_finish_bytes_on_main(
    WebKitURISchemeRequest* request,
    guint status_code,
    const char* reason,
    const char* content_type,
    GBytes* bytes,
    const std::string& content_disposition = {},
    const char* cache_control = nullptr)
{
    gsize len = bytes ? g_bytes_get_size(bytes) : 0;
    UNIQUE_PTR(GInputStream, g_object_unref) stream(
        bytes ? g_memory_input_stream_new_from_bytes(bytes)
              : g_memory_input_stream_new_from_data("", 0, nullptr)
    );
    UNIQUE_PTR(WebKitURISchemeResponse, g_object_unref) response(
        webkit_uri_scheme_response_new(stream.get(), static_cast<gint64>(len))
    );
    webkit_uri_scheme_response_set_status(response.get(), status_code, reason);
    webkit_uri_scheme_response_set_content_type(response.get(), content_type);

    SoupMessageHeaders* headers = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
    soup_message_headers_append(headers, "Content-Type", content_type);
    if (!content_disposition.empty()) {
        soup_message_headers_append(headers, "Content-Disposition", content_disposition.c_str());
    }
    if (cache_control && *cache_control) {
        soup_message_headers_append(headers, "Cache-Control", cache_control);
    }
    webkit_uri_scheme_response_set_http_headers(response.get(), headers);
    webkit_uri_scheme_request_finish_with_response(request, response.get());
}

struct PdfViewerSession {
    std::string token;
    std::string src_url;
    std::mutex doc_mutex;
    std::shared_ptr<CachedPdfDoc> active_doc;
};

constexpr size_t kMaxPdfBytes = 100ULL * 1024ULL * 1024ULL; // 100 MiB

std::string
generate_pdf_session_token()
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device rd;
    std::string token;
    token.reserve(32);
    for (int i = 0; i < 4; ++i) {
        const uint32_t v = rd();
        for (int shift = 28; shift >= 0; shift -= 4) {
            token.push_back(kHex[(v >> shift) & 0xFU]);
        }
    }
    return token;
}

bool
constant_time_equals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

std::shared_ptr<PdfViewerSession>
get_pdf_viewer_session(WebKitWebView* web_view)
{
    if (!web_view) return nullptr;
    auto* ptr = static_cast<std::shared_ptr<PdfViewerSession>*>(
        g_object_get_data(G_OBJECT(web_view), "orion-pdf-viewer-session"));
    return ptr ? *ptr : nullptr;
}

std::string
pdf_cache_key(orion::ProfileId profile_id, orion::PrivateMode private_mode, const std::string& src_url)
{
    return std::format("{}:{}:{}",
        profile_id.value,
        private_mode == orion::PrivateMode::yes ? 1 : 0,
        src_url);
}

bool
has_pdf_magic(const uint8_t* data, size_t len)
{
    if (!data || len < 5) return false;
    const size_t scan_len = std::min<size_t>(len, 1024);
    std::string_view header(reinterpret_cast<const char*>(data), scan_len);
    return header.find("%PDF-") != std::string_view::npos;
}

struct PdfOriginTuple {
    std::string scheme;
    std::string host;
    int port = 0;
};

std::optional<PdfOriginTuple>
extract_guri_origin(GUri* uri)
{
    if (!uri) return std::nullopt;
    const char* scheme_c = g_uri_get_scheme(uri);
    const char* host_c = g_uri_get_host(uri);
    if (!scheme_c || !*scheme_c || !host_c || !*host_c) {
        return std::nullopt;
    }
    PdfOriginTuple out;
    out.scheme = ascii_lower(scheme_c);
    out.host = ascii_lower(host_c);
    int port = g_uri_get_port(uri);
    if (port <= 0) {
        if (out.scheme == "http") port = 80;
        else if (out.scheme == "https") port = 443;
    }
    out.port = port;
    return out;
}

bool
response_forbids_pdf_caching(SoupMessageHeaders* resp_headers)
{
    if (!resp_headers) return false;
    if (const char* cc = soup_message_headers_get_list(resp_headers, "Cache-Control"); cc && *cc) {
        const std::string lower = ascii_lower(cc);
        if (lower.find("no-store") != std::string::npos
            || lower.find("private") != std::string::npos) {
            return true;
        }
    }
    if (const char* pragma = soup_message_headers_get_list(resp_headers, "Pragma"); pragma && *pragma) {
        const std::string lower = ascii_lower(pragma);
        if (lower.find("no-cache") != std::string::npos) {
            return true;
        }
    }
    return false;
}

void
pdf_finish_string_on_main(
    WebKitURISchemeRequest* request,
    guint status_code,
    const char* reason,
    const char* content_type,
    const std::string& body,
    const char* cache_control = nullptr)
{
    UNIQUE_PTR(GBytes, g_bytes_unref) bytes(g_bytes_new(body.data(), body.size()));
    pdf_finish_bytes_on_main(request, status_code, reason, content_type, bytes.get(), {}, cache_control);
}

std::shared_ptr<CachedPdfDoc>
load_pdf_doc_blocking(
    const std::string& src_url,
    const std::string& cookie_header,
    orion::ProfileId profile_id,
    orion::PrivateMode private_mode,
    const std::shared_ptr<PdfViewerSession>& viewer_session,
    std::string* out_error)
{
    if (viewer_session) {
        std::lock_guard<std::mutex> lock(viewer_session->doc_mutex);
        if (viewer_session->active_doc && viewer_session->active_doc->src_url == src_url) {
            return viewer_session->active_doc;
        }
    }

    const bool is_private = (private_mode == orion::PrivateMode::yes);
    const std::string cache_key = pdf_cache_key(profile_id, private_mode, src_url);
    if (!is_private && cookie_header.empty()) {
        if (auto cached = pdf_doc_cache().get(cache_key)) {
            if (viewer_session) {
                std::lock_guard<std::mutex> lock(viewer_session->doc_mutex);
                viewer_session->active_doc = cached;
            }
            return cached;
        }
    }

    const PopplerApi& api = poppler_api();
    if (!api.available) {
        if (out_error) *out_error = "Poppler library (libpoppler-glib.so.8) is not available on this system.";
        return nullptr;
    }

    static constexpr const char kLocalPdfError[] = "Could not open local PDF.";
    const bool is_local_file = g_ascii_strncasecmp(src_url.c_str(), "file://", 7) == 0;
    const bool is_http_url = g_ascii_strncasecmp(src_url.c_str(), "http://", 7) == 0
        || g_ascii_strncasecmp(src_url.c_str(), "https://", 8) == 0;
    bool response_forbids_cache = false;
    bool sent_auth_or_cookie = !cookie_header.empty();

    GBytes* raw_bytes = nullptr;
    if (is_local_file) {
        // Reject raw dot-segment traversal before/after decoding
        if (src_url.find("/../") != std::string::npos
            || src_url.ends_with("/..")
            || src_url.find("%2e%2e") != std::string::npos
            || src_url.find("%2E%2E") != std::string::npos
            || src_url.find("%2e%2E") != std::string::npos
            || src_url.find("%2E%2e") != std::string::npos) {
            if (out_error) *out_error = kLocalPdfError;
            return nullptr;
        }

        // Strip query/fragment before converting file:// URI to local path
        std::string clean_file_uri = src_url;
        if (size_t q = clean_file_uri.find_first_of("?#"); q != std::string::npos) {
            clean_file_uri.resize(q);
        }

        gchar* hostname = nullptr;
        GError* uri_err = nullptr;
        gchar* local_path = g_filename_from_uri(clean_file_uri.c_str(), &hostname, &uri_err);
        g_clear_error(&uri_err);
        const bool has_remote_host = (hostname && *hostname != '\0');
        g_free(hostname);
        if (!local_path || has_remote_host) {
            g_free(local_path);
            if (out_error) *out_error = kLocalPdfError;
            return nullptr;
        }
        std::string path_str(local_path);
        g_free(local_path);

        // Reject any '..' component in the decoded filesystem path
        std::filesystem::path fs_path(path_str);
        for (const auto& part : fs_path) {
            if (part == "..") {
                if (out_error) *out_error = kLocalPdfError;
                return nullptr;
            }
        }

        int fd = ::open(path_str.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if (out_error) *out_error = kLocalPdfError;
            return nullptr;
        }

        struct stat st{};
        if (::fstat(fd, &st) != 0
            || !S_ISREG(st.st_mode)
            || st.st_size <= 0
            || static_cast<uint64_t>(st.st_size) > kMaxPdfBytes) {
            ::close(fd);
            if (out_error) *out_error = kLocalPdfError;
            return nullptr;
        }

        std::vector<uint8_t> buf;
        buf.reserve(static_cast<size_t>(st.st_size));
        uint8_t chunk[65536];
        bool read_ok = true;
        while (true) {
            const ssize_t n = ::read(fd, chunk, sizeof(chunk));
            if (n > 0) {
                if (buf.size() + static_cast<size_t>(n) > kMaxPdfBytes) {
                    read_ok = false;
                    break;
                }
                buf.insert(buf.end(), chunk, chunk + n);
            } else if (n == 0) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                read_ok = false;
                break;
            }
        }
        ::close(fd);

        if (!read_ok || buf.empty() || !has_pdf_magic(buf.data(), buf.size())) {
            if (out_error) *out_error = kLocalPdfError;
            return nullptr;
        }

        raw_bytes = g_bytes_new(buf.data(), buf.size());
    } else if (is_http_url) {
        UNIQUE_PTR(GUri, g_uri_unref) orig_guri(g_uri_parse(src_url.c_str(), G_URI_FLAGS_NONE, nullptr));
        auto orig_origin = extract_guri_origin(orig_guri.get());
        if (!orig_origin) {
            if (out_error) *out_error = "Invalid PDF URL.";
            return nullptr;
        }

        UNIQUE_PTR(SoupSession, g_object_unref) session(soup_session_new());
        soup_session_set_user_agent(
            session.get(),
            "Mozilla/5.0 (X11; Ubuntu; Linux x86_64) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/60.5 Safari/605.1.15"
        );

        // Must outlive msg so the "restarted" signal callback never sees a dangling pointer.
        PdfOriginTuple expected_origin = *orig_origin;
        UNIQUE_PTR(SoupMessage, g_object_unref) msg(soup_message_new("GET", src_url.c_str()));
        if (!msg) {
            if (out_error) *out_error = "Invalid PDF URL.";
            return nullptr;
        }
        if (!cookie_header.empty()) {
            soup_message_headers_append(soup_message_get_request_headers(msg.get()), "Cookie", cookie_header.c_str());
        }
        if (soup_message_headers_get_one(soup_message_get_request_headers(msg.get()), "Authorization") != nullptr) {
            sent_auth_or_cookie = true;
        }

        // Strip Cookie and Authorization headers if redirected across origins.
        g_signal_connect(
            msg.get(),
            "restarted",
            G_CALLBACK(+[](SoupMessage* m, gpointer user_data) {
                const auto* orig = static_cast<const PdfOriginTuple*>(user_data);
                auto cur = extract_guri_origin(soup_message_get_uri(m));
                const bool same_origin = cur.has_value()
                    && cur->scheme == orig->scheme
                    && cur->host == orig->host
                    && cur->port == orig->port;
                if (!same_origin) {
                    SoupMessageHeaders* req_hdrs = soup_message_get_request_headers(m);
                    soup_message_headers_remove(req_hdrs, "Cookie");
                    soup_message_headers_remove(req_hdrs, "Authorization");
                }
            }),
            &expected_origin
        );

        GError* err = nullptr;
        UNIQUE_PTR(GInputStream, g_object_unref) stream(
            soup_session_send(session.get(), msg.get(), nullptr, &err)
        );
        if (!stream) {
            if (out_error) *out_error = err ? err->message : "Failed to download PDF.";
            g_clear_error(&err);
            return nullptr;
        }

        guint status = soup_message_get_status(msg.get());
        if (status >= 400) {
            if (out_error) *out_error = std::format("Server returned HTTP {}.", status);
            return nullptr;
        }

        SoupMessageHeaders* resp_hdrs = soup_message_get_response_headers(msg.get());
        response_forbids_cache = response_forbids_pdf_caching(resp_hdrs);
        if (resp_hdrs) {
            const goffset content_len = soup_message_headers_get_content_length(resp_hdrs);
            if (content_len > static_cast<goffset>(kMaxPdfBytes)) {
                if (out_error) *out_error = "PDF exceeds maximum allowed size (100 MiB).";
                return nullptr;
            }
        }

        std::vector<uint8_t> buf;
        uint8_t chunk[65536];
        while (true) {
            GError* read_err = nullptr;
            const gssize n = g_input_stream_read(stream.get(), chunk, sizeof(chunk), nullptr, &read_err);
            if (n > 0) {
                if (buf.size() + static_cast<size_t>(n) > kMaxPdfBytes) {
                    if (out_error) *out_error = "PDF exceeds maximum allowed size (100 MiB).";
                    return nullptr;
                }
                buf.insert(buf.end(), chunk, chunk + n);
            } else if (n == 0) {
                break;
            } else {
                if (out_error) *out_error = read_err ? read_err->message : "Failed to read PDF response.";
                g_clear_error(&read_err);
                return nullptr;
            }
        }

        raw_bytes = g_bytes_new(buf.data(), buf.size());
    } else {
        if (out_error) *out_error = "Unsupported PDF URL scheme.";
        return nullptr;
    }

    if (!raw_bytes || g_bytes_get_size(raw_bytes) == 0) {
        if (raw_bytes) g_bytes_unref(raw_bytes);
        if (out_error) *out_error = is_local_file ? kLocalPdfError : "PDF document is empty.";
        return nullptr;
    }

    GError* poppler_err = nullptr;
    PopplerDocumentOpaque* poppler_doc = api.document_new_from_bytes(raw_bytes, nullptr, &poppler_err);
    if (!poppler_doc) {
        if (out_error) {
            *out_error = is_local_file
                ? std::string(kLocalPdfError)
                : (poppler_err ? std::string(poppler_err->message) : std::string("Failed to parse PDF document."));
        }
        g_clear_error(&poppler_err);
        g_bytes_unref(raw_bytes);
        return nullptr;
    }

    auto doc = std::make_shared<CachedPdfDoc>();
    doc->src_url = src_url;
    doc->filename = pdf_extract_filename(src_url);
    doc->raw_bytes = raw_bytes;
    doc->poppler_doc = poppler_doc;

    if (char* title_c = api.document_get_title(poppler_doc)) {
        if (*title_c) doc->title = title_c;
        g_free(title_c);
    }
    if (doc->title.empty()) {
        doc->title = doc->filename;
    }

    int n_pages = api.document_get_n_pages(poppler_doc);
    doc->page_sizes.reserve(n_pages > 0 ? static_cast<size_t>(n_pages) : 0);
    for (int i = 0; i < n_pages; ++i) {
        PopplerPageOpaque* page = api.document_get_page(poppler_doc, i);
        double w = 612.0;
        double h = 792.0;
        if (page) {
            api.page_get_size(page, &w, &h);
            g_object_unref(G_OBJECT(page));
        }
        doc->page_sizes.emplace_back(w, h);
    }

    if (viewer_session) {
        std::lock_guard<std::mutex> lock(viewer_session->doc_mutex);
        viewer_session->active_doc = doc;
    }
    // Only store public, unauthenticated, non-private PDFs in the shared cache.
    if (!is_private && !sent_auth_or_cookie && !response_forbids_cache) {
        pdf_doc_cache().put(cache_key, doc);
    }
    return doc;
}

std::string
build_pdf_meta_json(const CachedPdfDoc& doc)
{
    std::string json;
    json.reserve(256 + doc.page_sizes.size() * 28);
    json += "{\"title\":";
    json += pdf_json_escape(doc.title);
    json += ",\"filename\":";
    json += pdf_json_escape(doc.filename);
    json += ",\"numPages\":";
    json += std::to_string(doc.page_sizes.size());
    json += ",\"pages\":[";
    for (size_t i = 0; i < doc.page_sizes.size(); ++i) {
        if (i > 0) json.push_back(',');
        json += std::format("{{\"w\":{:.2f},\"h\":{:.2f}}}", doc.page_sizes[i].first, doc.page_sizes[i].second);
    }
    json += "]}";
    return json;
}

cairo_status_t
cairo_png_write_vec_cb(void* closure, const unsigned char* data, unsigned int length)
{
    auto* vec = static_cast<std::vector<unsigned char>*>(closure);
    vec->insert(vec->end(), data, data + length);
    return CAIRO_STATUS_SUCCESS;
}

GBytes*
render_pdf_page_png(const std::shared_ptr<CachedPdfDoc>& doc, int page_index_0, double scale, int rot_deg, std::string* out_error)
{
    const PopplerApi& api = poppler_api();
    if (!api.available || !doc || !doc->poppler_doc) {
        if (out_error) *out_error = "PDF document not available.";
        return nullptr;
    }

    if (page_index_0 < 0 || static_cast<size_t>(page_index_0) >= doc->page_sizes.size()) {
        if (out_error) *out_error = "Page index out of range.";
        return nullptr;
    }

    scale = std::clamp(scale, 0.25, 4.0);
    rot_deg = ((rot_deg % 360) + 360) % 360;
    if (rot_deg != 90 && rot_deg != 180 && rot_deg != 270) rot_deg = 0;

    std::lock_guard<std::mutex> lock(doc->render_mutex);
    PopplerPageOpaque* page = api.document_get_page(doc->poppler_doc, page_index_0);
    if (!page) {
        if (out_error) *out_error = "Failed to load PDF page.";
        return nullptr;
    }
    defer([page] { g_object_unref(G_OBJECT(page)); });

    double pw = 612.0;
    double ph = 792.0;
    api.page_get_size(page, &pw, &ph);
    if (pw <= 0.0) pw = 612.0;
    if (ph <= 0.0) ph = 792.0;

    const bool swapped = (rot_deg == 90 || rot_deg == 270);
    const double eff_w = swapped ? ph : pw;
    const double eff_h = swapped ? pw : ph;

    constexpr double kMaxDim = 4096.0;
    double clamped_scale = scale;
    if (eff_w * clamped_scale > kMaxDim) clamped_scale = kMaxDim / eff_w;
    if (eff_h * clamped_scale > kMaxDim) clamped_scale = kMaxDim / eff_h;

    const int img_w = std::max(1, static_cast<int>(std::ceil(eff_w * clamped_scale)));
    const int img_h = std::max(1, static_cast<int>(std::ceil(eff_h * clamped_scale)));

    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, img_w, img_h);
    defer([surface] { cairo_surface_destroy(surface); });
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        if (out_error) *out_error = "Failed to allocate Cairo surface.";
        return nullptr;
    }

    cairo_t* cr = cairo_create(surface);
    defer([cr] { cairo_destroy(cr); });

    // Fill crisp white PDF page background
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);

    cairo_scale(cr, clamped_scale, clamped_scale);
    if (rot_deg == 90) {
        cairo_translate(cr, ph, 0.0);
        cairo_rotate(cr, M_PI / 2.0);
    } else if (rot_deg == 180) {
        cairo_translate(cr, pw, ph);
        cairo_rotate(cr, M_PI);
    } else if (rot_deg == 270) {
        cairo_translate(cr, 0.0, pw);
        cairo_rotate(cr, -M_PI / 2.0);
    }

    api.page_render(page, cr);

    std::vector<unsigned char> png_buf;
    png_buf.reserve(65536);
    if (cairo_surface_write_to_png_stream(surface, cairo_png_write_vec_cb, &png_buf) != CAIRO_STATUS_SUCCESS) {
        if (out_error) *out_error = "Failed to encode rendered page as PNG.";
        return nullptr;
    }

    return g_bytes_new(png_buf.data(), png_buf.size());
}

std::string
search_pdf_doc_json(const std::shared_ptr<CachedPdfDoc>& doc, const std::string& query)
{
    const PopplerApi& api = poppler_api();
    std::string out = "{\"query\":";
    out += pdf_json_escape(query);
    out += ",\"matches\":[";
    if (!api.available || !doc || !doc->poppler_doc || query.empty()) {
        out += "]}";
        return out;
    }

    gchar* q_fold = g_utf8_casefold(query.c_str(), -1);
    std::string needle = q_fold ? q_fold : query;
    g_free(q_fold);
    if (needle.empty()) {
        out += "]}";
        return out;
    }

    std::lock_guard<std::mutex> lock(doc->render_mutex);
    const size_t n_pages = doc->page_sizes.size();
    bool first = true;
    for (size_t i = 0; i < n_pages; ++i) {
        PopplerPageOpaque* page = api.document_get_page(doc->poppler_doc, static_cast<int>(i));
        if (!page) continue;
        char* text = api.page_get_text(page);
        g_object_unref(G_OBJECT(page));
        if (!text) continue;
        gchar* folded = g_utf8_casefold(text, -1);
        g_free(text);
        if (!folded) continue;
        std::string_view hay(folded);
        size_t count = 0;
        size_t pos = 0;
        while ((pos = hay.find(needle, pos)) != std::string_view::npos) {
            ++count;
            pos += needle.size();
        }
        g_free(folded);
        if (count > 0) {
            if (!first) out.push_back(',');
            first = false;
            out += std::format("{{\"page\":{},\"count\":{}}}", i + 1, count);
        }
    }
    out += "]}";
    return out;
}

const std::string&
pdf_viewer_html()
{
    static const std::string kHtml = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="color-scheme" content="light dark">
<meta http-equiv="Content-Security-Policy" content="default-src 'self'; img-src 'self' blob: data:; style-src 'self' 'unsafe-inline'; script-src 'self' 'unsafe-inline'; object-src 'none'; frame-ancestors 'none';">
<title>PDF Viewer</title>
<style>
  :root {
    --bg: #e8e9ed;
    --toolbar: rgba(248, 248, 250, 0.96);
    --toolbar-border: rgba(0, 0, 0, 0.1);
    --fg: #1d1d1f;
    --muted: #6e6e73;
    --btn-bg: rgba(0, 0, 0, 0.06);
    --btn-hover: rgba(0, 0, 0, 0.12);
    --input-bg: #ffffff;
    --accent: #0a84ff;
    --page-shadow: 0 4px 20px rgba(0, 0, 0, 0.18);
  }
  @media (prefers-color-scheme: dark) {
    :root {
      --bg: #1e1e22;
      --toolbar: rgba(34, 34, 38, 0.97);
      --toolbar-border: rgba(255, 255, 255, 0.1);
      --fg: #f2f2f7;
      --muted: #98989d;
      --btn-bg: rgba(255, 255, 255, 0.09);
      --btn-hover: rgba(255, 255, 255, 0.16);
      --input-bg: rgba(0, 0, 0, 0.35);
      --accent: #0a84ff;
      --page-shadow: 0 6px 26px rgba(0, 0, 0, 0.55);
    }
  }
  * { box-sizing: border-box; }
  html, body {
    margin: 0;
    padding: 0;
    height: 100%;
    background: var(--bg);
    color: var(--fg);
    font-family: -apple-system, BlinkMacSystemFont, "Inter", "Cantarell", system-ui, sans-serif;
    font-size: 13px;
  }
  .toolbar {
    position: sticky;
    top: 0;
    z-index: 20;
    height: 48px;
    padding: 0 14px;
    display: flex;
    align-items: center;
    gap: 10px;
    background: var(--toolbar);
    border-bottom: 1px solid var(--toolbar-border);
  }
  .doc-title {
    font-weight: 600;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
    max-width: 28vw;
    margin-right: auto;
  }
  .group {
    display: flex;
    align-items: center;
    gap: 4px;
  }
  .sep {
    width: 1px;
    height: 20px;
    background: var(--toolbar-border);
    margin: 0 4px;
  }
  button {
    appearance: none;
    border: 0;
    border-radius: 7px;
    height: 30px;
    padding: 0 10px;
    background: var(--btn-bg);
    color: var(--fg);
    font-size: 13px;
    font-weight: 500;
    cursor: pointer;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    white-space: nowrap;
  }
  button:hover { background: var(--btn-hover); }
  button:disabled { opacity: 0.45; cursor: default; }
  input[type="number"], input[type="search"] {
    height: 30px;
    border-radius: 7px;
    border: 1px solid var(--toolbar-border);
    background: var(--input-bg);
    color: var(--fg);
    padding: 0 8px;
    font-size: 13px;
  }
  #page-input { width: 54px; text-align: center; }
  #search-input { width: 150px; }
  .muted { color: var(--muted); }
  #zoom-label { min-width: 48px; text-align: center; font-variant-numeric: tabular-nums; }
  #viewer {
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: 18px;
    padding: 20px 16px 40px 16px;
  }
  .page-wrap {
    position: relative;
    background: #ffffff;
    box-shadow: var(--page-shadow);
    border-radius: 3px;
    overflow: hidden;
    display: flex;
    align-items: center;
    justify-content: center;
  }
  .page-wrap.search-hit {
    outline: 3px solid var(--accent);
    outline-offset: 2px;
  }
  .page-wrap img {
    display: block;
    width: 100%;
    height: 100%;
    user-select: none;
  }
  .page-badge {
    position: absolute;
    bottom: 8px;
    right: 8px;
    font-size: 11px;
    padding: 2px 7px;
    border-radius: 999px;
    background: rgba(0, 0, 0, 0.55);
    color: #fff;
    pointer-events: none;
    opacity: 0;
    transition: opacity 0.15s;
  }
  .page-wrap:hover .page-badge { opacity: 1; }
  #status {
    margin: 80px auto;
    max-width: 480px;
    text-align: center;
    color: var(--muted);
    line-height: 1.5;
  }
  #status .err { color: #ff453a; font-weight: 600; margin-bottom: 8px; }
  @media print {
    .toolbar, .page-badge { display: none !important; }
    body, #viewer { background: #fff !important; padding: 0 !important; gap: 0 !important; }
    .page-wrap { box-shadow: none !important; page-break-after: always; margin: 0 auto; }
  }
</style>
</head>
<body>
  <div class="toolbar">
    <div id="doc-title" class="doc-title">Loading PDF…</div>
    <div class="group">
      <button id="prev-btn" title="Previous Page">‹</button>
      <input id="page-input" type="number" min="1" value="1" aria-label="Page">
      <span class="muted">/ <span id="page-total">-</span></span>
      <button id="next-btn" title="Next Page">›</button>
    </div>
    <div class="sep"></div>
    <div class="group">
      <button id="zoom-out" title="Zoom Out">−</button>
      <span id="zoom-label">100%</span>
      <button id="zoom-in" title="Zoom In">+</button>
      <button id="fit-width" title="Fit Width">Fit</button>
      <button id="rotate-btn" title="Rotate 90°">↻</button>
    </div>
    <div class="sep"></div>
    <div class="group">
      <input id="search-input" type="search" placeholder="Find in PDF…" aria-label="Find in PDF">
      <span id="search-status" class="muted"></span>
    </div>
    <div class="sep"></div>
    <div class="group">
      <button id="print-btn" title="Print">Print</button>
      <button id="download-btn" title="Download PDF">Download</button>
    </div>
  </div>
  <div id="status">Loading document…</div>
  <main id="viewer"></main>
<script>
(() => {
  const qs = new URLSearchParams(location.search);
  const src = qs.get('src') || '';
  const encSrc = encodeURIComponent(src);
  const token = '__ORION_PDF_TOKEN__';
  const encToken = encodeURIComponent(token);

  const titleEl = document.getElementById('doc-title');
  const statusEl = document.getElementById('status');
  const viewerEl = document.getElementById('viewer');
  const pageInput = document.getElementById('page-input');
  const pageTotal = document.getElementById('page-total');
  const zoomLabel = document.getElementById('zoom-label');
  const searchInput = document.getElementById('search-input');
  const searchStatus = document.getElementById('search-status');

  function showStatusError(heading, detail) {
    statusEl.replaceChildren();
    const errDiv = document.createElement('div');
    errDiv.className = 'err';
    errDiv.textContent = heading;
    statusEl.appendChild(errDiv);
    if (detail) {
      const detailDiv = document.createElement('div');
      detailDiv.textContent = String(detail);
      statusEl.appendChild(detailDiv);
    }
  }

  let meta = null;
  let zoom = 1.25;
  let rotation = 0;
  let currentPage = 1;
  let observer = null;
  let searchMatches = [];
  let searchMatchIdx = -1;

  function pageDisplayDims(p) {
    const swapped = (rotation === 90 || rotation === 270);
    const pw = swapped ? p.h : p.w;
    const ph = swapped ? p.w : p.h;
    return { w: Math.round(pw * zoom), h: Math.round(ph * zoom) };
  }

  function renderPageEl(wrap) {
    const n = Number(wrap.dataset.page);
    const dpr = Math.min(window.devicePixelRatio || 1, 2.5);
    const renderScale = +(zoom * dpr).toFixed(3);
    const key = `${renderScale}:${rotation}`;
    if (wrap.dataset.renderedKey === key) return;
    wrap.dataset.renderedKey = key;

    let img = wrap.querySelector('img');
    if (!img) {
      img = document.createElement('img');
      img.alt = `Page ${n}`;
      img.decoding = 'async';
      wrap.prepend(img);
    }
    img.src = `orion://pdf/page?src=${encSrc}&token=${encToken}&n=${n}&scale=${renderScale}&rot=${rotation}`;
  }

  function rebuildPages() {
    if (!meta) return;
    if (observer) observer.disconnect();
    viewerEl.replaceChildren();
    zoomLabel.textContent = `${Math.round(zoom * 100)}%`;

    observer = new IntersectionObserver((entries) => {
      for (const entry of entries) {
        if (entry.isIntersecting) {
          renderPageEl(entry.target);
        }
      }
      // Track most visible page
      let bestPage = currentPage;
      let bestRatio = 0;
      for (const el of viewerEl.children) {
        const rect = el.getBoundingClientRect();
        const vis = Math.max(0, Math.min(rect.bottom, window.innerHeight) - Math.max(rect.top, 48));
        const ratio = vis / Math.max(1, rect.height);
        if (ratio > bestRatio) {
          bestRatio = ratio;
          bestPage = Number(el.dataset.page);
        }
      }
      currentPage = bestPage;
      if (document.activeElement !== pageInput) {
        pageInput.value = String(currentPage);
      }
    }, { rootMargin: '600px 0px', threshold: [0, 0.25, 0.6] });

    meta.pages.forEach((p, idx) => {
      const n = idx + 1;
      const dims = pageDisplayDims(p);
      const wrap = document.createElement('div');
      wrap.className = 'page-wrap';
      wrap.dataset.page = String(n);
      wrap.style.width = `${dims.w}px`;
      wrap.style.height = `${dims.h}px`;

      const badge = document.createElement('div');
      badge.className = 'page-badge';
      badge.textContent = `${n} / ${meta.numPages}`;
      wrap.appendChild(badge);

      viewerEl.appendChild(wrap);
      observer.observe(wrap);
    });
  }

  function scrollToPage(n) {
    if (!meta) return;
    n = Math.max(1, Math.min(meta.numPages, n));
    currentPage = n;
    pageInput.value = String(n);
    const target = viewerEl.querySelector(`.page-wrap[data-page="${n}"]`);
    if (target) {
      target.scrollIntoView({ behavior: 'smooth', block: 'start' });
    }
  }

  function fitToWidth() {
    if (!meta || !meta.pages.length) return;
    const p = meta.pages[Math.max(0, currentPage - 1)];
    const swapped = (rotation === 90 || rotation === 270);
    const pw = swapped ? p.h : p.w;
    const avail = Math.max(320, window.innerWidth - 48);
    zoom = Math.max(0.4, Math.min(3.5, avail / pw));
    rebuildPages();
  }

  function applySearchHighlight() {
    for (const el of viewerEl.children) {
      el.classList.remove('search-hit');
    }
    if (!searchMatches.length) {
      searchStatus.textContent = searchInput.value.trim() ? '0' : '';
      return;
    }
    const totalHits = searchMatches.reduce((acc, m) => acc + m.count, 0);
    const cur = searchMatches[searchMatchIdx];
    searchStatus.textContent = `${searchMatchIdx + 1}/${searchMatches.length} (${totalHits})`;
    const target = viewerEl.querySelector(`.page-wrap[data-page="${cur.page}"]`);
    if (target) {
      target.classList.add('search-hit');
      target.scrollIntoView({ behavior: 'smooth', block: 'center' });
    }
  }

  async function runSearch(query) {
    query = (query || '').trim();
    if (!query) {
      searchMatches = [];
      searchMatchIdx = -1;
      applySearchHighlight();
      return;
    }
    searchStatus.textContent = '…';
    try {
      const resp = await fetch(`orion://pdf/search?src=${encSrc}&token=${encToken}&q=${encodeURIComponent(query)}`);
      const data = await resp.json();
      searchMatches = data.matches || [];
      searchMatchIdx = searchMatches.length ? 0 : -1;
      applySearchHighlight();
    } catch (_) {
      searchStatus.textContent = '';
    }
  }

  document.getElementById('prev-btn').addEventListener('click', () => scrollToPage(currentPage - 1));
  document.getElementById('next-btn').addEventListener('click', () => scrollToPage(currentPage + 1));
  pageInput.addEventListener('change', () => scrollToPage(parseInt(pageInput.value, 10) || 1));

  document.getElementById('zoom-in').addEventListener('click', () => {
    zoom = Math.min(3.5, +(zoom * 1.2).toFixed(3));
    rebuildPages();
  });
  document.getElementById('zoom-out').addEventListener('click', () => {
    zoom = Math.max(0.4, +(zoom / 1.2).toFixed(3));
    rebuildPages();
  });
  document.getElementById('fit-width').addEventListener('click', fitToWidth);
  document.getElementById('rotate-btn').addEventListener('click', () => {
    rotation = (rotation + 90) % 360;
    rebuildPages();
  });
  document.getElementById('print-btn').addEventListener('click', () => {
    for (const el of viewerEl.children) renderPageEl(el);
    setTimeout(() => window.print(), 250);
  });
  document.getElementById('download-btn').addEventListener('click', () => {
    location.href = `orion://pdf/raw?src=${encSrc}&token=${encToken}`;
  });

  let searchTimer = 0;
  searchInput.addEventListener('input', () => {
    clearTimeout(searchTimer);
    searchTimer = setTimeout(() => runSearch(searchInput.value), 220);
  });
  searchInput.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && searchMatches.length) {
      e.preventDefault();
      searchMatchIdx = (searchMatchIdx + (e.shiftKey ? searchMatches.length - 1 : 1)) % searchMatches.length;
      applySearchHighlight();
    }
  });

  window.addEventListener('keydown', (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f') {
      e.preventDefault();
      searchInput.focus();
      searchInput.select();
    } else if (document.activeElement === document.body) {
      if (e.key === '+' || e.key === '=') {
        zoom = Math.min(3.5, +(zoom * 1.2).toFixed(3));
        rebuildPages();
      } else if (e.key === '-') {
        zoom = Math.max(0.4, +(zoom / 1.2).toFixed(3));
        rebuildPages();
      } else if (e.key === '0') {
        fitToWidth();
      }
    }
  });

  if (!src) {
    showStatusError('No PDF URL provided.');
    return;
  }

  fetch(`orion://pdf/meta?src=${encSrc}&token=${encToken}`)
    .then(async (resp) => {
      if (!resp.ok) {
        const msg = await resp.text();
        throw new Error(msg || `HTTP ${resp.status}`);
      }
      return resp.json();
    })
    .then((data) => {
      meta = data;
      document.title = meta.title || meta.filename || 'PDF Viewer';
      titleEl.textContent = meta.title || meta.filename || 'PDF Viewer';
      pageTotal.textContent = String(meta.numPages);
      pageInput.max = String(meta.numPages);
      statusEl.style.display = 'none';
      fitToWidth();
    })
    .catch((err) => {
      showStatusError('Could not display PDF', (err && err.message) ? err.message : err);
    });
})();
</script>
</body>
</html>)HTML";
    return kHtml;
}

} // namespace

void
WebExtensionWebViewFactoryImpl::on_orion_scheme_request(WebKitURISchemeRequest* request)
{
    const gchar* uri_c = webkit_uri_scheme_request_get_uri(request);
    if (!uri_c || !g_str_has_prefix(uri_c, "orion://pdf/")) {
        not_found_response(request);
        return;
    }

    WebKitWebView* web_view = webkit_uri_scheme_request_get_web_view(request);
    if (!web_view) {
        forbidden_response(request);
        return;
    }

    const char* after_prefix = uri_c + std::strlen("orion://pdf/");
    std::string_view rest(after_prefix);
    size_t q_pos = rest.find('?');
    std::string_view endpoint = (q_pos == std::string_view::npos) ? rest : rest.substr(0, q_pos);
    auto params = parse_query_params(uri_c);

    if (endpoint == "viewer" || endpoint.empty()) {
        auto viewer_session = std::make_shared<PdfViewerSession>();
        viewer_session->token = generate_pdf_session_token();
        if (auto it = params.find("src"); it != params.end()) {
            viewer_session->src_url = it->second;
        }
        g_object_set_data_full(
            G_OBJECT(web_view),
            "orion-pdf-viewer-session",
            new std::shared_ptr<PdfViewerSession>(viewer_session),
            [](gpointer data) {
                delete static_cast<std::shared_ptr<PdfViewerSession>*>(data);
            }
        );

        std::string html = pdf_viewer_html();
        static constexpr std::string_view kTokenPlaceholder = "__ORION_PDF_TOKEN__";
        if (const size_t pos = html.find(kTokenPlaceholder); pos != std::string::npos) {
            html.replace(pos, kTokenPlaceholder.size(), viewer_session->token);
        }
        pdf_finish_string_on_main(request, 200, "OK", "text/html; charset=utf-8", html, "no-store");
        return;
    }

    // Sub-endpoints (/meta, /page, /search, /raw) MUST originate from an active orion://pdf/
    // viewer WebView, present the matching per-viewer random token, and match the viewer's own src.
    const gchar* top_uri = webkit_web_view_get_uri(web_view);
    if (!top_uri || !g_str_has_prefix(top_uri, "orion://pdf/")) {
        forbidden_response(request);
        return;
    }

    auto src_it = params.find("src");
    if (src_it == params.end() || src_it->second.empty()) {
        pdf_finish_string_on_main(request, 400, "Bad Request", "text/plain; charset=utf-8", "Missing src parameter");
        return;
    }

    const std::string src_url = src_it->second;
    auto viewer_session = get_pdf_viewer_session(web_view);
    auto tok_it = params.find("token");
    if (!viewer_session
        || viewer_session->src_url.empty()
        || viewer_session->src_url != src_url
        || tok_it == params.end()
        || !constant_time_equals(tok_it->second, viewer_session->token)) {
        forbidden_response(request);
        return;
    }

    // Belt-and-suspenders: if the WebView's top-level URI carries a src param, ensure it also matches.
    auto top_params = parse_query_params(top_uri);
    if (auto top_src = top_params.find("src"); top_src == top_params.end() || top_src->second != src_url) {
        forbidden_response(request);
        return;
    }

    std::string endpoint_str(endpoint);
    const orion::ProfileId pid = profile_id();
    const orion::PrivateMode pmode = private_mode();

    auto launch_worker = [request_ref = std::shared_ptr<WebKitURISchemeRequest>(
                              WEBKIT_URI_SCHEME_REQUEST(g_object_ref(request)),
                              [](WebKitURISchemeRequest* r) { g_object_unref(r); }),
                          src_url,
                          endpoint_str,
                          params,
                          pid,
                          pmode,
                          viewer_session](std::string cookie_header)
    {
        std::thread([request_ref, src_url, endpoint_str, params, pid, pmode, viewer_session,
                     cookie_header = std::move(cookie_header)]() {
            cirrus::apple_silicon::apply_background_thread_qos(cirrus::apple_silicon::detect_profile());
            struct MainReply {
                std::shared_ptr<WebKitURISchemeRequest> request;
                guint status = 200;
                std::string reason = "OK";
                std::string content_type = "text/plain; charset=utf-8";
                std::string content_disposition;
                std::string cache_control;
                GBytes* bytes = nullptr;

                ~MainReply() {
                    if (bytes) g_bytes_unref(bytes);
                }
            };

            auto reply = std::make_unique<MainReply>();
            reply->request = request_ref;

            std::string load_err;
            auto doc = load_pdf_doc_blocking(src_url, cookie_header, pid, pmode, viewer_session, &load_err);
            if (!doc) {
                reply->status = 502;
                reply->reason = "Bad Gateway";
                reply->content_type = "text/plain; charset=utf-8";
                reply->cache_control = "no-store";
                reply->bytes = g_bytes_new(load_err.data(), load_err.size());
            } else if (endpoint_str == "meta") {
                std::string json = build_pdf_meta_json(*doc);
                reply->content_type = "application/json; charset=utf-8";
                reply->cache_control = "no-store";
                reply->bytes = g_bytes_new(json.data(), json.size());
            } else if (endpoint_str == "raw") {
                reply->content_type = "application/pdf";
                reply->cache_control = "no-store";
                std::string safe_name = doc->filename;
                for (char& c : safe_name) {
                    if (c == '"' || c == '\\' || c == '\r' || c == '\n') c = '_';
                }
                reply->content_disposition = std::format("attachment; filename=\"{}\"", safe_name);
                reply->bytes = g_bytes_ref(doc->raw_bytes);
            } else if (endpoint_str == "search") {
                auto q_it = params.find("q");
                std::string q = (q_it != params.end()) ? q_it->second : std::string();
                std::string json = search_pdf_doc_json(doc, q);
                reply->content_type = "application/json; charset=utf-8";
                reply->cache_control = "no-store";
                reply->bytes = g_bytes_new(json.data(), json.size());
            } else if (endpoint_str == "page") {
                int page_num = 1;
                double scale = 1.5;
                int rot = 0;
                if (auto it = params.find("n"); it != params.end()) {
                    page_num = std::atoi(it->second.c_str());
                }
                if (auto it = params.find("scale"); it != params.end()) {
                    scale = g_ascii_strtod(it->second.c_str(), nullptr);
                    if (scale <= 0.0) scale = 1.5;
                }
                if (auto it = params.find("rot"); it != params.end()) {
                    rot = std::atoi(it->second.c_str());
                }
                std::string render_err;
                GBytes* png = render_pdf_page_png(doc, page_num - 1, scale, rot, &render_err);
                if (!png) {
                    reply->status = 500;
                    reply->reason = "Internal Server Error";
                    reply->content_type = "text/plain; charset=utf-8";
                    reply->cache_control = "no-store";
                    reply->bytes = g_bytes_new(render_err.data(), render_err.size());
                } else {
                    reply->content_type = "image/png";
                    reply->cache_control = (pmode == orion::PrivateMode::yes || !cookie_header.empty())
                        ? "no-store"
                        : "private, max-age=300";
                    reply->bytes = png;
                }
            } else {
                reply->status = 404;
                reply->reason = "Not Found";
                static constexpr const char kNotFound[] = "404 Not Found";
                reply->bytes = g_bytes_new(kNotFound, sizeof(kNotFound) - 1);
            }

            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<MainReply> r(static_cast<MainReply*>(data));
                pdf_finish_bytes_on_main(
                    r->request.get(),
                    r->status,
                    r->reason.c_str(),
                    r->content_type.c_str(),
                    r->bytes,
                    r->content_disposition,
                    r->cache_control.empty() ? nullptr : r->cache_control.c_str()
                );
                return G_SOURCE_REMOVE;
            }, reply.release());
        }).detach();
    };

    // If already held by this viewer session or local file, skip cookie lookup and launch immediately.
    bool has_session_doc = false;
    {
        std::lock_guard<std::mutex> lock(viewer_session->doc_mutex);
        has_session_doc = (viewer_session->active_doc && viewer_session->active_doc->src_url == src_url);
    }
    const bool is_http_src = g_ascii_strncasecmp(src_url.c_str(), "http://", 7) == 0
        || g_ascii_strncasecmp(src_url.c_str(), "https://", 8) == 0;
    if (has_session_doc || !is_http_src) {
        launch_worker("");
        return;
    }

    // Grab session cookies for HTTP(S) PDF requests so authenticated PDFs load cleanly
    WebKitNetworkSession* session = sync_network_session();
    WebKitCookieManager* cookie_mgr = session ? webkit_network_session_get_cookie_manager(session) : nullptr;
    if (!cookie_mgr) {
        launch_worker("");
        return;
    }

    auto* launcher = new std::function<void(std::string)>(std::move(launch_worker));
    webkit_cookie_manager_get_cookies(
        cookie_mgr,
        src_url.c_str(),
        nullptr,
        +[](GObject* source, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<std::function<void(std::string)>> fn(
                static_cast<std::function<void(std::string)>*>(user_data));
            std::string cookie_header;
            GError* err = nullptr;
            GList* cookies = webkit_cookie_manager_get_cookies_finish(WEBKIT_COOKIE_MANAGER(source), res, &err);
            g_clear_error(&err);
            for (GList* l = cookies; l != nullptr; l = l->next) {
                auto* cookie = static_cast<SoupCookie*>(l->data);
                const char* cname = soup_cookie_get_name(cookie);
                const char* cval = soup_cookie_get_value(cookie);
                if (cname && *cname) {
                    if (!cookie_header.empty()) cookie_header += "; ";
                    cookie_header += cname;
                    cookie_header += '=';
                    if (cval) cookie_header += cval;
                }
            }
            if (cookies) {
                g_list_free_full(cookies, reinterpret_cast<GDestroyNotify>(soup_cookie_free));
            }
            (*fn)(std::move(cookie_header));
        },
        launcher
    );
}

void
WebExtensionWebViewFactoryImpl::configure_spellcheck(WebKitWebContext* context)
{
    if (!context) return;

    // Derive spellcheck languages from system locale (fallback to en_US)
    std::vector<std::string> lang_storage;
    const gchar* const* locale_langs = g_get_language_names();
    if (locale_langs) {
        for (size_t i = 0; locale_langs[i] != nullptr; ++i) {
            std::string lang = locale_langs[i];
            if (size_t dot = lang.find('.'); dot != std::string::npos) {
                lang.resize(dot);
            }
            if (size_t at = lang.find('@'); at != std::string::npos) {
                lang.resize(at);
            }
            if (lang.empty() || lang == "C" || lang == "POSIX") {
                continue;
            }
            if (std::find(lang_storage.begin(), lang_storage.end(), lang) == lang_storage.end()) {
                lang_storage.push_back(std::move(lang));
            }
        }
    }
    if (lang_storage.empty()) {
        lang_storage.push_back("en_US");
    }

    std::vector<const char*> lang_ptrs;
    lang_ptrs.reserve(lang_storage.size() + 1);
    for (const auto& l : lang_storage) {
        lang_ptrs.push_back(l.c_str());
    }
    lang_ptrs.push_back(nullptr);

    webkit_web_context_set_spell_checking_languages(context, lang_ptrs.data());
    webkit_web_context_set_spell_checking_enabled(
        context,
        orion::settings::browsing::check_spelling_while_typing.default_value() ? TRUE : FALSE
    );

    if (!global_core_api) return;

    const orion::ProfileId pid = profile_id();
    std::weak_ptr<WebExtensionWebViewFactory> self_weak = weak_from_this();

    global_core_api->get_setting(
        pid,
        orion::settings::browsing::check_spelling_while_typing,
        [self_weak](orion::GetSettingReply<bool> reply) {
            if (reply.err) {
                VERIFY_LOG(reply.err);
                return;
            }
            auto locked = self_weak.lock();
            if (!locked) return;
            auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(locked.get());
            if (impl->m_context) {
                webkit_web_context_set_spell_checking_enabled(impl->m_context.get(), reply.value ? TRUE : FALSE);
            }
        }
    );

    if (m_spellcheck_setting_observer == orion::ObserverId(0)) {
        const std::string target_key = orion::settings::browsing::check_spelling_while_typing.key();
        m_spellcheck_setting_observer = global_core_api->settings_change().add_observer(
            [self_weak, pid, target_key](const orion::SettingsChange& change) {
                auto locked = self_weak.lock();
                if (!locked) return;
                auto* impl = static_cast<WebExtensionWebViewFactoryImpl*>(locked.get());
                if (!impl->m_context) return;

                for (const auto& updated : change.updated) {
                    if (updated.profile_id == pid && updated.key == target_key) {
                        bool enabled = orion::settings::browsing::check_spelling_while_typing.default_value();
                        if (!orion::settings::unmarshal_value(updated.new_value, &enabled)) {
                            webkit_web_context_set_spell_checking_enabled(impl->m_context.get(), enabled ? TRUE : FALSE);
                        }
                    }
                }
            }
        );
    }
}

static uint64_t
detect_total_ram_mb()
{
    const long phys_pages = sysconf(_SC_PHYS_PAGES);
    const long page_size = sysconf(_SC_PAGESIZE);
    if (phys_pages <= 0 || page_size <= 0) {
        return 0;
    }
    return (static_cast<uint64_t>(phys_pages) * static_cast<uint64_t>(page_size)) / (1024ULL * 1024ULL);
}

static MemoryPressureSettingsPtr
create_memory_pressure_settings(bool is_network_process)
{
    const auto& apple = cirrus::apple_silicon::detect_profile();
    const uint64_t total_mb = apple.total_ram_mb > 0 ? apple.total_ram_mb : detect_total_ram_mb();

    const bool compact_apple_uma =
        apple.is_apple_silicon && total_mb > 0 && total_mb <= 8ULL * 1024ULL;

    guint limit_mb = 3072U;
    double conservative_threshold = 0.25;
    double strict_threshold = 0.50;
    constexpr double kill_threshold = 0.95;

    if (is_network_process) {
        conservative_threshold = 0.30;
        strict_threshold = 0.55;
        if (total_mb > 0 && total_mb <= 8ULL * 1024ULL) {
            limit_mb = 512U;
        } else if (total_mb == 0 || total_mb <= 16ULL * 1024ULL ||
                   (apple.is_apple_silicon && total_mb <= 24ULL * 1024ULL)) {
            limit_mb = 768U;
        } else {
            limit_mb = 1024U;
        }
    } else {
        // Keep conservative/strict GC & cache reclamation early (512 MiB / 921 MiB on 8 GiB UMA)
        // while keeping the hard OOM-kill ceiling high enough (2–4 GiB) that real heavy sites
        // like GitHub, Figma, and YouTube on Retina HiDPI / 16 KiB pages are never falsely killed.
        if (total_mb > 0 && total_mb <= 8ULL * 1024ULL) {
            limit_mb = 2048U;
            conservative_threshold = 0.25; // ~512 MiB gentle reclaim
            strict_threshold = 0.45;       // ~921 MiB strict reclaim
        } else if (total_mb == 0 || total_mb <= 16ULL * 1024ULL ||
                   (apple.is_apple_silicon && total_mb <= 24ULL * 1024ULL)) {
            limit_mb = 3072U;
            conservative_threshold = 0.25; // ~768 MiB gentle reclaim
            strict_threshold = 0.50;       // ~1536 MiB strict reclaim
        } else {
            limit_mb = 4096U;
            conservative_threshold = 0.25; // ~1024 MiB gentle reclaim
            strict_threshold = 0.50;       // ~2048 MiB strict reclaim
        }
    }

    MemoryPressureSettingsPtr settings(webkit_memory_pressure_settings_new());
    webkit_memory_pressure_settings_set_memory_limit(settings.get(), limit_mb);
    // Conservative threshold (< default strict 0.50) is set first, then strict, then kill.
    webkit_memory_pressure_settings_set_conservative_threshold(settings.get(), conservative_threshold);
    webkit_memory_pressure_settings_set_strict_threshold(settings.get(), strict_threshold);
    // Only terminate genuinely runaway multi-GB leaks before they trigger a system-wide OOM kill.
    webkit_memory_pressure_settings_set_kill_threshold(settings.get(), kill_threshold);
    // 30s poll on <= 8 GiB UMA (faster reclaim without swap); 60s on >= 16 GiB to halve wakeups.
    webkit_memory_pressure_settings_set_poll_interval(settings.get(), compact_apple_uma ? 30.0 : 60.0);
    return settings;
}

namespace {

struct CachedPowerFeatures {
    WebKitFeature* prefer_near_60fps = nullptr;
    WebKitFeature* force_webgl_low_power = nullptr;
    WebKitFeature* interrupt_video_on_visibility_change = nullptr;
    WebKitFeature* require_gesture_to_load_video = nullptr;
};

const CachedPowerFeatures&
cached_power_features()
{
    static const CachedPowerFeatures features = [] {
        CachedPowerFeatures result{};
        if (WebKitFeatureList* list = webkit_settings_get_all_features()) {
            const gsize count = webkit_feature_list_get_length(list);
            for (gsize i = 0; i < count; ++i) {
                WebKitFeature* feat = webkit_feature_list_get(list, i);
                if (!feat) {
                    continue;
                }
                const char* id = webkit_feature_get_identifier(feat);
                if (g_strcmp0(id, "PreferPageRenderingUpdatesNear60FPS") == 0) {
                    result.prefer_near_60fps = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "ForceWebGLUsesLowPower") == 0) {
                    result.force_webgl_low_power = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "InterruptVideoOnPageVisibilityChange") == 0) {
                    result.interrupt_video_on_visibility_change = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "RequiresUserGestureToLoadVideo") == 0) {
                    result.require_gesture_to_load_video = webkit_feature_ref(feat);
                }
            }
            webkit_feature_list_unref(list);
        }
        return result;
    }();
    return features;
}

struct CachedForegroundFeatures {
    WebKitFeature* hidden_page_dom_timer_throttling = nullptr;
    WebKitFeature* drop_near_suspended_assertion = nullptr;
    WebKitFeature* allow_webgl_in_workers = nullptr;
    WebKitFeature* canvas_color_space = nullptr;
    WebKitFeature* support_hdr_display = nullptr;
    WebKitFeature* support_hdr_compositor_tonemapping = nullptr;
    WebKitFeature* allow_media_hw_fallback = nullptr;
};

const CachedForegroundFeatures&
cached_foreground_features()
{
    static const CachedForegroundFeatures features = [] {
        CachedForegroundFeatures result{};
        if (WebKitFeatureList* list = webkit_settings_get_all_features()) {
            const gsize count = webkit_feature_list_get_length(list);
            for (gsize i = 0; i < count; ++i) {
                WebKitFeature* feat = webkit_feature_list_get(list, i);
                if (!feat) {
                    continue;
                }
                const char* id = webkit_feature_get_identifier(feat);
                if (g_strcmp0(id, "HiddenPageDOMTimerThrottlingAutoIncreases") == 0) {
                    result.hidden_page_dom_timer_throttling = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "ShouldDropNearSuspendedAssertionAfterDelay") == 0) {
                    result.drop_near_suspended_assertion = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "AllowWebGLInWorkers") == 0) {
                    result.allow_webgl_in_workers = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "CanvasColorSpace") == 0) {
                    result.canvas_color_space = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "SupportHDRDisplay") == 0) {
                    result.support_hdr_display = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "SupportHDRCompositorTonemapping") == 0) {
                    result.support_hdr_compositor_tonemapping = webkit_feature_ref(feat);
                } else if (g_strcmp0(id, "AllowMediaContentTypesRequiringHardwareSupportAsFallback") == 0) {
                    result.allow_media_hw_fallback = webkit_feature_ref(feat);
                }
            }
            webkit_feature_list_unref(list);
        }
        return result;
    }();
    return features;
}

void
apply_power_state_to_settings(WebKitSettings* settings, const cirrus::power::PowerState& state)
{
    if (!settings) {
        return;
    }
    const auto& feats = cached_power_features();
    const gboolean save_power = state.should_save_power() ? TRUE : FALSE;
    const gboolean aggressive = state.is_aggressive() ? TRUE : FALSE;

    if (feats.prefer_near_60fps) {
        webkit_settings_set_feature_enabled(settings, feats.prefer_near_60fps, save_power);
    }
    if (feats.force_webgl_low_power) {
        webkit_settings_set_feature_enabled(settings, feats.force_webgl_low_power, save_power);
    }
    if (feats.interrupt_video_on_visibility_change) {
        // Hidden tabs should never decode video frames even on AC power.
        webkit_settings_set_feature_enabled(settings, feats.interrupt_video_on_visibility_change, TRUE);
    }
    if (feats.require_gesture_to_load_video) {
        webkit_settings_set_feature_enabled(settings, feats.require_gesture_to_load_video, aggressive);
    }
    // Require a user gesture by default for media playback when saving power; explicit
    // per-site WebKitWebsitePolicies autoplay overrides continue to take precedence.
    webkit_settings_set_media_playback_requires_user_gesture(settings, save_power);
}

void
apply_power_state_to_context(WebKitWebContext* context, const cirrus::power::PowerState& /*state*/)
{
    if (!context) {
        return;
    }
    // Use DOCUMENT_BROWSER even on AC to cut WebProcess RSS 20-40% while keeping fast bfcache.
    webkit_web_context_set_cache_model(context, WEBKIT_CACHE_MODEL_DOCUMENT_BROWSER);
}

struct PowerTrackedRegistry {
    std::vector<WebKitSettings*> foreground_settings;
    std::vector<WebKitWebContext*> web_contexts;
    cirrus::power::ListenerId listener_id = 0;
};

PowerTrackedRegistry&
power_tracked_registry()
{
    static auto* instance = new PowerTrackedRegistry();
    return *instance;
}

void
ensure_power_listener_registered()
{
    auto& reg = power_tracked_registry();
    if (reg.listener_id != 0) {
        return;
    }
    reg.listener_id = cirrus::power::subscribe([](const cirrus::power::PowerState& state) {
        auto& r = power_tracked_registry();
        for (WebKitSettings* settings : r.foreground_settings) {
            apply_power_state_to_settings(settings, state);
        }
        for (WebKitWebContext* context : r.web_contexts) {
            apply_power_state_to_context(context, state);
        }
    });
}

void
on_tracked_settings_finalized(gpointer, GObject* where_the_object_was)
{
    auto& reg = power_tracked_registry();
    std::erase(reg.foreground_settings, reinterpret_cast<WebKitSettings*>(where_the_object_was));
}

void
on_tracked_context_finalized(gpointer, GObject* where_the_object_was)
{
    auto& reg = power_tracked_registry();
    std::erase(reg.web_contexts, reinterpret_cast<WebKitWebContext*>(where_the_object_was));
}

void
track_foreground_settings(WebKitSettings* settings)
{
    if (!settings) {
        return;
    }
    ensure_power_listener_registered();
    apply_power_state_to_settings(settings, cirrus::power::current_state());

    auto& reg = power_tracked_registry();
    if (std::find(reg.foreground_settings.begin(), reg.foreground_settings.end(), settings) ==
        reg.foreground_settings.end()) {
        reg.foreground_settings.push_back(settings);
        g_object_weak_ref(G_OBJECT(settings), on_tracked_settings_finalized, nullptr);
    }
}

void
track_web_context(WebKitWebContext* context)
{
    if (!context) {
        return;
    }
    ensure_power_listener_registered();
    apply_power_state_to_context(context, cirrus::power::current_state());

    auto& reg = power_tracked_registry();
    if (std::find(reg.web_contexts.begin(), reg.web_contexts.end(), context) ==
        reg.web_contexts.end()) {
        reg.web_contexts.push_back(context);
        g_object_weak_ref(G_OBJECT(context), on_tracked_context_finalized, nullptr);
    }
}

} // namespace

WebKitWebContext*
WebExtensionWebViewFactoryImpl::sync_web_context()
{
    if(!m_context) {
        auto web_memory_pressure = create_memory_pressure_settings(/*is_network_process=*/false);
        m_context.reset(WEBKIT_WEB_CONTEXT(g_object_new(
            WEBKIT_TYPE_WEB_CONTEXT,
            "memory-pressure-settings", web_memory_pressure.get(),
            NULL
        )));
        track_web_context(m_context.get());
        cirrus::activity_monitor::attach_web_context(m_context.get());
        if (const char* fc_file = std::getenv("FONTCONFIG_FILE"); fc_file && fc_file[0] != '\0') {
            webkit_web_context_add_path_to_sandbox(m_context.get(), fc_file, TRUE);
        }
        // Note: WebKitGTK rejects /dev/* and /sys/* in webkit_web_context_add_path_to_sandbox()
        // with g_critical; BubblewrapLauncher manages V4L2/DRM device bindings internally.
        register_schemes();

        // TODO: Should these gresource-font scheme registrations be made by calling
        // WebExtensionWebViewFactoryImpl::register_scheme instead?
        WebKitSecurityManager* security_manager = webkit_web_context_get_security_manager(m_context.get());
        webkit_security_manager_register_uri_scheme_as_secure(security_manager, "gresource-font");
        webkit_web_context_register_uri_scheme(
            m_context.get(),
            "gresource-font",
            [](WebKitURISchemeRequest* request, gpointer user_data){((WebExtensionWebViewFactoryImpl*)user_data)->on_gresource_font_scheme_request(request);},
            this,
            NULL
        );

        // Register orion:// URI scheme for built-in viewers (e.g. orion://pdf/)
        // Register as local + secure (NOT cors_enabled) so untrusted web origins cannot
        // frame, link, or fetch orion:// URLs.
        webkit_security_manager_register_uri_scheme_as_secure(security_manager, "orion");
        webkit_security_manager_register_uri_scheme_as_local(security_manager, "orion");
        webkit_web_context_register_uri_scheme(
            m_context.get(),
            "orion",
            [](WebKitURISchemeRequest* request, gpointer user_data){
                static_cast<WebExtensionWebViewFactoryImpl*>(user_data)->on_orion_scheme_request(request);
            },
            this,
            nullptr
        );

        configure_spellcheck(m_context.get());
    }
    return m_context.get();
}

void
WebExtensionWebViewFactoryImpl::register_scheme(
    const WebExtensionSchemeRegistration& registration,
    WebExtensionSchemeRequestHandler handler
)
{
    WebKitSecurityManager* security_manager = webkit_web_context_get_security_manager(m_context.get());
    if(registration.secure) {
        webkit_security_manager_register_uri_scheme_as_secure(security_manager, registration.scheme.c_str());
    }
    if(registration.cors_enabled) {
        webkit_security_manager_register_uri_scheme_as_cors_enabled(security_manager, registration.scheme.c_str());
    }

    webkit_web_context_register_uri_scheme(
        m_context.get(),
        registration.scheme.c_str(),
        [](WebKitURISchemeRequest* request, gpointer user_data){
            auto* handler = static_cast<WebExtensionSchemeRequestHandler*>(user_data);
            on_extension_scheme_request(request, *handler);
        },
        new WebExtensionSchemeRequestHandler(std::move(handler)),
        [](gpointer user_data){
            delete static_cast<WebExtensionSchemeRequestHandler*>(user_data);
        }
    );
}

WebKitNetworkSession*
WebExtensionWebViewFactoryImpl::sync_network_session()
{
    if(!m_network_session) {
        static bool s_network_memory_pressure_configured = false;
        if (!s_network_memory_pressure_configured) {
            auto network_memory_pressure = create_memory_pressure_settings(/*is_network_process=*/true);
            webkit_network_session_set_memory_pressure_settings(network_memory_pressure.get());
            s_network_memory_pressure_configured = true;
        }

        if(private_mode() == orion::PrivateMode::yes) {
            // Use a true in-memory ephemeral session so private browsing never persists
            // cookies, cache, storage, or favicons to disk.
            m_network_session.reset(webkit_network_session_new_ephemeral());
            WebKitCookieManager* cookie_manager = webkit_network_session_get_cookie_manager(m_network_session.get());
            orion::register_cookie_max_age_clamp(cookie_manager, profile_id());
        } else {
            std::vector<std::string> base_path = WebExtensionWebViewFactory::get_profile_path_parts(
                profile_id(),
                private_mode()
            );

            std::vector<std::string> cookie_path = base_path;
            cookie_path.push_back("cookies.sqlite");

            std::vector<std::string> data_dir = base_path;
            data_dir.push_back("data");

            std::vector<std::string> cache_dir = base_path;
            cache_dir.push_back("cache");

            m_network_session.reset(
                webkit_network_session_new(
                    orion::str::join_strings(data_dir, G_DIR_SEPARATOR_S).c_str(),
                    orion::str::join_strings(cache_dir, G_DIR_SEPARATOR_S).c_str()
                )
            );
            WebKitCookieManager* cookie_manager = webkit_network_session_get_cookie_manager(m_network_session.get());
            webkit_cookie_manager_set_persistent_storage(
                cookie_manager,
                orion::str::join_strings(cookie_path, G_DIR_SEPARATOR_S).c_str(),
                WebKitCookiePersistentStorage::WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE
            );
            orion::register_cookie_max_age_clamp(cookie_manager, profile_id());

            WebKitWebsiteDataManager* website_data_manager = webkit_network_session_get_website_data_manager(m_network_session.get());
            webkit_website_data_manager_set_favicons_enabled(website_data_manager, TRUE);
        }

        // Enable ITP (Intelligent Tracking Prevention) by default
        webkit_network_session_set_itp_enabled(m_network_session.get(), TRUE);

        orion::ProfileId* profile_id =
            new orion::ProfileId(this->profile_id());
        g_signal_connect_data(m_network_session.get(), "download-started", G_CALLBACK(orion::on_download_started), profile_id,
            [](gpointer data, GClosure* closure){ delete static_cast<orion::ProfileId*>(data); }, G_CONNECT_DEFAULT);
    }
    return m_network_session.get();
}

// static void
// reader_check_cb(WebKitUserContentManager* user_content_manager, JSCValue* value, OrionWebkitWebview* view)
// {
//     if(!jsc_value_is_boolean(value))
//     {
//         orion::log_warning("is_probably_readerable.js script returned non boolean");
//         return;

//     }
//     g_object_set(view, "is-readerable", jsc_value_to_boolean(value), NULL);
// }

// void
// WebExtensionWebViewFactoryImpl::user_content_manager_initialize_readerability_check(WebKitUserContentManager* manager, OrionWebkitWebview* web_view)
// {
//     //this message handler needs to match the one in is_probably_readerable.js
//     webkit_user_content_manager_register_script_message_handler(manager, "readerCheck", READABILITY_SCRIPT_WORLD);
//     g_signal_connect(manager, "script-message-received::readerCheck", G_CALLBACK(reader_check_cb), web_view);

//     if(!m_is_probably_readerable_script)
//     {
//         GError* err = NULL;
//         GBytes* js_bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/scripts/is_probably_readerable.js", G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
//         if(err)
//         {
//             orion::log_error("%s", err->message);
//             g_error_free(err);
//             return;
//         }

//         gsize data_size = 0;
//         gconstpointer js_data = g_bytes_get_data(js_bytes, &data_size);
//         gchar* js_string = g_strndup(static_cast<const gchar*>(js_data), data_size);

//         g_bytes_unref(js_bytes);

//         m_is_probably_readerable_script.reset(webkit_user_script_new_for_world(js_string, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
//             WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END, READABILITY_SCRIPT_WORLD, NULL, NULL)); 
//         g_free(js_string);
//     }
//     webkit_user_content_manager_add_script(manager, m_is_probably_readerable_script.get());
// }

namespace {

bool
host_has_gstreamer_autodetect_plugin()
{
    static const bool has_autodetect = []() -> bool {
        std::vector<std::filesystem::path> dirs = {
            "/usr/lib/gstreamer-1.0",
            "/usr/lib64/gstreamer-1.0",
            "/usr/lib/x86_64-linux-gnu/gstreamer-1.0",
            "/usr/lib/aarch64-linux-gnu/gstreamer-1.0",
            "/app/lib/gstreamer-1.0",
        };
        for (const char* env_name : {"GST_PLUGIN_PATH", "GST_PLUGIN_PATH_1_0", "GST_PLUGIN_SYSTEM_PATH_1_0"}) {
            if (const char* env_val = std::getenv(env_name); env_val && env_val[0] != '\0') {
                std::string s(env_val);
                size_t start = 0;
                while (start < s.size()) {
                    const size_t colon = s.find(':', start);
                    const size_t end = (colon == std::string::npos) ? s.size() : colon;
                    if (end > start) {
                        dirs.emplace_back(s.substr(start, end - start));
                    }
                    start = (colon == std::string::npos) ? s.size() : colon + 1;
                }
            }
        }

        bool found_core = false;
        std::error_code ec;
        for (const auto& dir : dirs) {
            if (std::filesystem::exists(dir / "libgstautodetect.so", ec) && !ec) {
                return true;
            }
            ec.clear();
            if (std::filesystem::exists(dir / "libgstcoreelements.so", ec) && !ec) {
                found_core = true;
            }
            ec.clear();
        }
        if (found_core) {
            orion::log_warning(
                "GStreamer autoaudiosink plugin (libgstautodetect.so / gst-plugins-good) not found; "
                "disabling HTML5 media playback to prevent WebKitWebProcess SIGABRT crashes. "
                "Install gst-plugins-good to enable audio/video.");
            return false;
        }
        // Unusual distro layout (e.g. NixOS/Guix store paths): do not false-positive.
        return true;
    }();
    return has_autodetect;
}

} // namespace

WebViewRef 
WebExtensionWebViewFactoryImpl::sync_web_view_common(WebViewRef related_view, bool is_background_view)
{
    auto world = parent_world().lock();
    if(!world) return nullptr;
    auto profile_bridge = world->profile_bridge().lock();
    if(!profile_bridge) return nullptr;
    WebKitWebContext* context = sync_web_context();
    WebKitNetworkSession* network_session = sync_network_session();
    const gboolean media_supported = host_has_gstreamer_autodetect_plugin() ? TRUE : FALSE;
    WebKitSettings* settings = webkit_settings_new_with_settings(
        "enable-write-console-messages-to-stdout", ENABLE_WRITE_CONSOLE_MESSAGES_TO_STDOUT,
        "enable-developer-extras", is_background_view ? FALSE : TRUE,
        "enable-back-forward-navigation-gestures", FALSE, // Orion handles two-finger swipe back/forward in trackpad_gestures.cpp to support custom history (including Start Page)
        //NOTE: specific known good user agent that avoids issues with cloudflare turnstile (https://www.scholarshipscanada.com/News/9/1415/Scholar-News) and also claude.ai
        //at time of writing, the "Ubuntu" substring seems to be freely replaceable while still passing these checks
        "user-agent", "Mozilla/5.0 (X11; Ubuntu; Linux x86_64) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/60.5 Safari/605.1.15",
        // Keep GPU compositing, 2D canvas, bfcache, and media/WebGL/WebRTC explicitly enabled
        // for foreground views; disable GPU/EGL/WebGL/2D-canvas/bfcache for invisible extension
        // background views to avoid unnecessary VRAM and GPU context allocation.
        "hardware-acceleration-policy", is_background_view
            ? WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER
            : WEBKIT_HARDWARE_ACCELERATION_POLICY_ALWAYS,
        "enable-2d-canvas-acceleration", is_background_view ? FALSE : TRUE,
        "enable-page-cache", is_background_view ? FALSE : TRUE,
        "enable-smooth-scrolling", is_background_view ? FALSE : TRUE,
        "enable-webgl", is_background_view ? FALSE : TRUE,
        "enable-media", media_supported,
        "enable-webrtc", media_supported,
        "enable-mediasource", media_supported,
        "enable-webaudio", media_supported,
        "enable-media-capabilities", media_supported,
        "enable-encrypted-media", media_supported,
        "javascript-can-open-windows-automatically", FALSE,
        NULL
    );

    const std::string default_font = orion::settings::appearance::default_font_family.default_value();
    const std::string monospace_font = orion::settings::appearance::monospaced_font_family.default_value();
    webkit_settings_set_default_font_family(settings, default_font.c_str());
    webkit_settings_set_sans_serif_font_family(settings, default_font.c_str());
    webkit_settings_set_serif_font_family(settings, "serif");
    webkit_settings_set_monospace_font_family(settings, monospace_font.c_str());
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    webkit_settings_set_enable_dns_prefetching(settings, is_background_view ? FALSE : TRUE);
    G_GNUC_END_IGNORE_DEPRECATIONS

    if (!is_background_view) {
        const auto& feats = cached_foreground_features();
        auto enable_feature = [&](WebKitFeature* feat) {
            if (feat) {
                webkit_settings_set_feature_enabled(settings, feat, TRUE);
            }
        };

        // Always-on WebKitGTK 2.54.3 power features: progressive background DOM timer
        // throttling and dropping near-suspended process assertions after grace delay.
        enable_feature(feats.hidden_page_dom_timer_throttling);
        enable_feature(feats.drop_near_suspended_assertion);
        // Enable off-main-thread WebGL and Display P3 wide-gamut 2D Canvas.
        enable_feature(feats.allow_webgl_in_workers);
        enable_feature(feats.canvas_color_space);

        // Apple Silicon Linux hardware features (Liquid Retina XDR HDR + AVD HW codec path):
        const auto& apple = cirrus::apple_silicon::detect_profile();
        if (apple.is_apple_silicon) {
            if (apple.has_apple_dcp) {
                enable_feature(feats.support_hdr_display);
                enable_feature(feats.support_hdr_compositor_tonemapping);
            }
            enable_feature(feats.allow_media_hw_fallback);
        }

        // Apply dynamic power-state features (60fps cap, low-power WebGL, visibility video
        // interruption, gesture-to-load video) and subscribe for live AC/battery/LPM updates.
        track_foreground_settings(settings);
    }

    WebKitUserContentManager* user_content_manager = webkit_user_content_manager_new();
    OrionWebkitWebview* orion_webkit_webview = NULL;
    if(!related_view)
    {
        orion_webkit_webview = (OrionWebkitWebview*)g_object_new(ORION_WEBKIT_WEBVIEW_TYPE,
            "web-context", context,
            "network-session", network_session,
            "settings", settings,
            "user-content-manager", user_content_manager,
            NULL
        );
    }
    else
    {
        g_assert(webkit_web_view_get_context(WEBKIT_WEB_VIEW(related_view.get())) == context);
        g_assert(webkit_web_view_get_network_session(WEBKIT_WEB_VIEW(related_view.get())) == network_session);
        orion_webkit_webview = (OrionWebkitWebview*)g_object_new(ORION_WEBKIT_WEBVIEW_TYPE,
            "related-view", related_view.get(),
            "settings", settings,
            "user-content-manager", user_content_manager,
            NULL
        );
    }

    auto web_view_bridge = create_web_view_bridge().lock();
    if(!web_view_bridge) {
        g_object_ref_sink(orion_webkit_webview);
        g_object_unref(orion_webkit_webview);
        g_object_unref(settings);
        g_object_unref(user_content_manager);
        return nullptr;
    }
    auto web_view_host = orion::create_app_web_view_host(
        *web_view_bridge,
        reinterpret_cast<OpaqueWebView*>(orion_webkit_webview),
        parent_world());
    g_object_set_data_full(
        G_OBJECT(orion_webkit_webview), "orion-web-view-host",
        web_view_host.release(),
        [](gpointer data) {
            delete static_cast<orion::bridge::WebViewHost*>(data);
        });

    if(is_background_view) {
        g_object_set_data(
            G_OBJECT(orion_webkit_webview),
            "orion-extension-view-kind",
            const_cast<char*>("background"));
    } else {
        cirrus::activity_monitor::track_web_view(WEBKIT_WEB_VIEW(orion_webkit_webview));
        g_signal_connect(
            orion_webkit_webview,
            "notify::is-playing-audio",
            G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer) {
                dew_mpris_on_webview_audio_changed(obj);
            }),
            nullptr);
    }
    if(related_view) {
        const gchar* opener_uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(related_view.get()));
        g_object_set_data_full(
            G_OBJECT(orion_webkit_webview),
            "orion-opener-uri",
            g_strdup((opener_uri && *opener_uri) ? opener_uri : "about:blank"),
            g_free);
    }

    configure_web_view(*web_view_bridge);
    for(const auto& [filter_id, filter] : m_dnr_filters) {
        if(filter) {
            webkit_user_content_manager_add_filter(user_content_manager, filter);
        }
    }

    // Track webkit webviews (with weak refs only) to be able to manage their content filters,
    // compacting expired weak refs on creation so the vector never grows unboundedly.
    std::erase_if(m_orion_webkit_webviews, [](const orion::gtk::WeakRefWrapper& ref) {
        return !ref.lock();
    });
    orion::gtk::WeakRefWrapper orion_webkit_webview_weak(orion_webkit_webview);
    m_orion_webkit_webviews.push_back(orion_webkit_webview_weak);
    m_orion_webkit_webviews_change->notify({.created = {orion_webkit_webview_weak}});

    g_object_unref(settings);
    g_object_unref(user_content_manager);
    return WebViewRef((OpaqueWebView*)g_object_ref_sink(orion_webkit_webview));
}

WebViewRef
WebExtensionWebViewFactoryImpl::sync_web_view_for_content(WebViewRef related_view)
{
    return sync_web_view_common(std::move(related_view));
}

WebViewRef
WebExtensionWebViewFactoryImpl::sync_web_view_for_extension_popup(orion::ExtensionId extension_id, WebViewRef related_view)
{
    std::optional<std::string> popup_uri = document_uri(
        extension_id, WebExtensionDocumentKind::popup);
    orion::log_debug("popup uri: %s", popup_uri.value_or("<null>").c_str());
    if(!popup_uri) {
        return nullptr;
    }

    WebViewRef web_view = sync_web_view_common(std::move(related_view));
    if(web_view) {
        g_object_set_data(
            G_OBJECT(web_view.get()),
            "orion-extension-view-kind",
            const_cast<char*>("popup"));
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(web_view.get()), popup_uri.value().c_str());
    }

    return web_view;
}

void
WebExtensionWebViewFactoryImpl::web_view_for_content(WebViewReply reply)
{
    when_ready([weak_factory = weak_from_this(), reply = std::move(reply)] {
        auto factory = weak_factory.lock();
        if(!factory) return;
        reply(static_cast<WebExtensionWebViewFactoryImpl&>(*factory)
            .sync_web_view_for_content());
    });
}

WebViewRef
WebExtensionWebViewFactoryImpl::web_view_for_content_synchronous(WebViewRef related_view)
{
    if(is_ready())
    {
        return sync_web_view_for_content(std::move(related_view));
    }
    else
    {
        return NULL;
    }
}

void
WebExtensionWebViewFactoryImpl::web_view_for_extension_popup(orion::ExtensionId extension_id, WebViewReply reply)
{
    when_ready([weak_factory = weak_from_this(), reply = std::move(reply), extension_id] {
        auto factory = weak_factory.lock();
        if(!factory) return;
        reply(static_cast<WebExtensionWebViewFactoryImpl&>(*factory)
            .sync_web_view_for_extension_popup(extension_id));
    });
}

bool
WebExtensionWebViewFactoryImpl::show_extension_background_web_inspector(orion::ExtensionId extension_id)
{
    auto it = m_background_web_views.find(extension_id);
    if(it == m_background_web_views.end()) {
        orion::log_warning(
            "WebExtensionWebView> No background page for extension {%s} in profile %lld",
            extension_id.value.c_str(),
            profile_id().value
        );
        return false;
    }

    WebKitWebInspector* inspector = webkit_web_view_get_inspector(WEBKIT_WEB_VIEW(it->second.get()));
    webkit_web_inspector_show(inspector);
    return true;
}

OpaqueNetworkSession*
WebExtensionWebViewFactoryImpl::network_session()
{
    return (OpaqueNetworkSession*)sync_network_session();
}

std::vector<orion::gtk::WeakRefWrapper>
WebExtensionWebViewFactoryImpl::web_views()
{
    return m_orion_webkit_webviews;
}

orion::Observable<WebViewMapChange>&
WebExtensionWebViewFactoryImpl::web_views_change() const
{
    return *m_orion_webkit_webviews_change;
}

void
WebExtensionWebViewFactoryImpl::set_web_views_observer(orion::ObserverId observer_id)
{
    m_web_views_observer = observer_id;
}

orion::ObserverId
WebExtensionWebViewFactoryImpl::web_views_observer() const
{
    return m_web_views_observer;
}

ContentFilterStore*
WebExtensionWebViewFactoryImpl::filter_store()
{
    return &m_filter_store;
}

} // namespace WebExtensions

#else // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

namespace WebExtensions {

class WebExtensionWebViewFactoryImpl
    : public WebExtensionWebViewFactory {
public:
    explicit WebExtensionWebViewFactoryImpl(
        orion::bridge::WebViewFactoryBridge& bridge)
        : WebExtensionWebViewFactory(bridge) {
    }

    void web_view_for_content(WebViewReply reply) override {
        if(reply) reply(nullptr);
    }

    WebViewRef web_view_for_content_synchronous(WebViewRef related_webview) override { return nullptr; }

    void web_view_for_extension_popup(
        orion::ExtensionId extension_id, WebViewReply reply) override {
        if(reply) reply(nullptr);
    }

    bool show_extension_background_web_inspector(orion::ExtensionId extension_id) override { return false; }

    void update_background_pages(const WebExtensionBackgroundPagesChange& change) override {}

    void register_scheme(
        const WebExtensionSchemeRegistration& registration,
        WebExtensionSchemeRequestHandler handler
    ) override {}

    std::vector<orion::gtk::WeakRefWrapper>
    web_views() override
    {
        return {};
    }

    orion::Observable<WebViewMapChange>&
    web_views_change() const override
    {
        static orion::Observable<WebViewMapChange> dummy;
        return dummy;
    }

    void
    set_web_views_observer(orion::ObserverId observer_id) override
    {
    }

    orion::ObserverId
    web_views_observer() const override
    {
        return {};
    }

    OpaqueNetworkSession*
    network_session() override
    {
        return nullptr;
    }

    ContentFilterStore*
    filter_store() override
    {
        return &m_filter_store;
    }

private:
    ContentFilterStore m_filter_store{};
};

} // namespace WebExtensions

#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

std::shared_ptr<WebExtensionWebViewFactory>
WebExtensionWebViewFactory::create(
    orion::bridge::WebViewFactoryBridge& bridge)
{
    auto factory =
        std::make_shared<WebExtensionWebViewFactoryImpl>(bridge);
    factory->m_attachment = bridge.attach(*factory);
    return factory;
}

void
web_view_unref(OpaqueWebView* web_view)
{
    g_object_unref(web_view);
}

std::vector<std::string>
WebExtensionWebViewFactory::get_profile_path_parts(orion::ProfileId profile_id, orion::PrivateMode private_mode)
{
    std::vector<std::string> base_path{
        g_get_user_cache_dir(),
        APPLICATION_COMMAND,
        std::to_string(profile_id.value)
    };

    if (private_mode == orion::PrivateMode::yes) {
        base_path.push_back("private");
    }

    return base_path;
}

namespace WebExtensions {

void
apply_extension_action_state_to_button(
    GtkWidget* extension_button_box,
    const WebExtensionActionState& state)
{
    if(!extension_button_box) return;
    GtkWidget* first = gtk_widget_get_first_child(extension_button_box);
    if(!first || !GTK_IS_BUTTON(first)) return;
    GtkButton* button = GTK_BUTTON(first);

    gtk_widget_set_sensitive(GTK_WIDGET(button), state.enabled ? TRUE : FALSE);
    gtk_widget_set_opacity(GTK_WIDGET(button), state.enabled ? 1.0 : 0.45);

    if(state.title && !state.title->empty()) {
        gtk_widget_set_tooltip_text(GTK_WIDGET(button), state.title->c_str());
        if(GtkWidget* label = gtk_widget_get_next_sibling(first); label && GTK_IS_LABEL(label)) {
            gtk_label_set_text(GTK_LABEL(label), state.title->c_str());
        }
    }

    // Ensure button child is a GtkOverlay hosting the icon GtkImage + a corner badge GtkLabel.
    GtkWidget* child = gtk_button_get_child(button);
    GtkOverlay* overlay = nullptr;
    GtkWidget* image_widget = nullptr;
    GtkLabel* badge_label = nullptr;

    if(child && GTK_IS_OVERLAY(child)) {
        overlay = GTK_OVERLAY(child);
        image_widget = gtk_overlay_get_child(overlay);
        badge_label = GTK_LABEL(g_object_get_data(G_OBJECT(overlay), "orion-ext-badge-label"));
    } else {
        overlay = GTK_OVERLAY(gtk_overlay_new());
        if(child) {
            g_object_ref(child);
            gtk_button_set_child(button, nullptr);
            gtk_overlay_set_child(overlay, child);
            g_object_unref(child);
            image_widget = child;
        }
        badge_label = GTK_LABEL(gtk_label_new(""));
        gtk_widget_set_halign(GTK_WIDGET(badge_label), GTK_ALIGN_END);
        gtk_widget_set_valign(GTK_WIDGET(badge_label), GTK_ALIGN_END);
        gtk_widget_set_can_target(GTK_WIDGET(badge_label), FALSE);
        gtk_widget_set_visible(GTK_WIDGET(badge_label), FALSE);
        gtk_widget_add_css_class(GTK_WIDGET(badge_label), "extension-badge");
        gtk_overlay_add_overlay(overlay, GTK_WIDGET(badge_label));
        g_object_set_data(G_OBJECT(overlay), "orion-ext-badge-label", badge_label);
        gtk_button_set_child(button, GTK_WIDGET(overlay));
    }

    if(state.icon_data && !state.icon_data->empty()) {
        UNIQUE_PTR(GBytes, g_bytes_unref) bytes(
            g_bytes_new(state.icon_data->data(), state.icon_data->size()));
        UNIQUE_PTR(GdkTexture, g_object_unref) texture(
            gdk_texture_new_from_bytes(bytes.get(), nullptr));
        if(texture) {
            if(image_widget && GTK_IS_IMAGE(image_widget)) {
                gtk_image_set_from_paintable(GTK_IMAGE(image_widget), GDK_PAINTABLE(texture.get()));
                gtk_image_set_pixel_size(GTK_IMAGE(image_widget), 24);
            } else {
                GtkWidget* img = gtk_image_new_from_paintable(GDK_PAINTABLE(texture.get()));
                gtk_image_set_pixel_size(GTK_IMAGE(img), 24);
                gtk_overlay_set_child(overlay, img);
            }
            gtk_button_set_has_frame(button, FALSE);
        }
    }

    if(badge_label) {
        if(state.badge_text.empty()) {
            gtk_widget_set_visible(GTK_WIDGET(badge_label), FALSE);
        } else {
            gtk_label_set_text(badge_label, state.badge_text.c_str());
            gtk_widget_set_visible(GTK_WIDGET(badge_label), TRUE);

            const std::string bg = state.badge_background_color.empty()
                ? std::string("#4a4a4f")
                : state.badge_background_color;
            const std::string css =
                "label.extension-badge {"
                "  background-color: " + bg + ";"
                "  color: #ffffff;"
                "  font-size: 9px;"
                "  font-weight: 700;"
                "  border-radius: 6px;"
                "  padding: 0px 3px;"
                "  min-height: 12px;"
                "  min-width: 10px;"
                "}";
            GtkCssProvider* provider = static_cast<GtkCssProvider*>(
                g_object_get_data(G_OBJECT(badge_label), "orion-ext-badge-css"));
            if(!provider) {
                provider = gtk_css_provider_new();
                g_object_set_data_full(
                    G_OBJECT(badge_label), "orion-ext-badge-css",
                    provider, g_object_unref);
                G_GNUC_BEGIN_IGNORE_DEPRECATIONS
                gtk_style_context_add_provider(
                    gtk_widget_get_style_context(GTK_WIDGET(badge_label)),
                    GTK_STYLE_PROVIDER(provider),
                    GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
                G_GNUC_END_IGNORE_DEPRECATIONS
            }
            gtk_css_provider_load_from_string(provider, css.c_str());
        }
    }
}

} // namespace WebExtensions
