#include "util/mpris_service.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gio/gio.h>
#include <rfl/json.hpp>

#include <common/src/log.h>

#include "app.h"
#include "util/jsc_util.h"
#include "util/ref_util.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"

namespace {

constexpr const char* k_mpris_bus_name = "org.mpris.MediaPlayer2.cirrus";
constexpr const char* k_mpris_object_path = "/org/mpris/MediaPlayer2";
constexpr const char* k_mpris_player_iface = "org.mpris.MediaPlayer2.Player";
constexpr const char* k_track_id_path = "/org/mpris/MediaPlayer2/cirrus/track/active";

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
constexpr const char* k_mpris_handler_name = "cirrusMprisState";
constexpr const char* k_mpris_script_world = "cirrus-mpris";
constexpr const char* k_mpris_signal_name = "script-message-received::cirrusMprisState";

// Passive capture-phase listener installed once per document in an isolated script world.
// Posts compact JSON on media state transitions only — zero periodic polling timers.
constexpr const char* k_mpris_observer_js = R"JS(
(() => {
    if (window.__cirrusMprisInstalled) {
        if (typeof window.__cirrusMprisPush === 'function') {
            window.__cirrusMprisPush(false, true);
        }
        return;
    }
    window.__cirrusMprisInstalled = true;

    const handler = window.webkit &&
        window.webkit.messageHandlers &&
        window.webkit.messageHandlers.cirrusMprisState;
    if (!handler) return;

    let lastSig = '';
    let settleTimer = 0;

    const isMediaEl = (el) =>
        el instanceof HTMLMediaElement ||
        (el && (el.tagName === 'VIDEO' || el.tagName === 'AUDIO'));

    const pickActiveMedia = (preferred) => {
        if (isMediaEl(preferred) && !preferred.paused && !preferred.ended && preferred.readyState > 0) {
            return preferred;
        }
        const list = document.querySelectorAll('video, audio');
        let fallbackReady = null;
        let firstEl = null;
        for (let i = 0; i < list.length; ++i) {
            const m = list[i];
            if (!firstEl) firstEl = m;
            if (!m.paused && !m.ended && m.readyState > 0) return m;
            if (!fallbackReady && m.readyState > 0) fallbackReady = m;
        }
        if (isMediaEl(preferred)) return preferred;
        return fallbackReady || firstEl;
    };

    const pushState = (fromSeek, force, preferred) => {
        const activeEl = pickActiveMedia(preferred);
        const ms = navigator.mediaSession || null;
        const md = (ms && ms.metadata) ? ms.metadata : null;
        const elPlaying = !!(activeEl && !activeEl.paused && !activeEl.ended && activeEl.readyState > 0);
        const hasMedia = !!activeEl || (!!ms && (ms.playbackState === 'playing' || ms.playbackState === 'paused'));
        const playing = elPlaying || (!!ms && ms.playbackState === 'playing');

        if (!hasMedia && lastSig === '') return;

        const title = (md && md.title) ? String(md.title) : (document.title || '');
        const artist = (md && md.artist) ? String(md.artist) : (location.hostname || '');
        const album = (md && md.album) ? String(md.album) : '';
        let artUrl = '';
        if (md && Array.isArray(md.artwork) && md.artwork.length > 0) {
            const bestArt = md.artwork[md.artwork.length - 1];
            if (bestArt && bestArt.src) artUrl = String(bestArt.src);
        }
        const durationUs = (activeEl && Number.isFinite(activeEl.duration) && activeEl.duration > 0)
            ? Math.round(activeEl.duration * 1000000) : 0;
        const positionUs = (activeEl && Number.isFinite(activeEl.currentTime) && activeEl.currentTime >= 0)
            ? Math.round(activeEl.currentTime * 1000000) : 0;
        const rate = (activeEl && Number.isFinite(activeEl.playbackRate) && activeEl.playbackRate > 0)
            ? activeEl.playbackRate : 1.0;
        const volume = (activeEl && Number.isFinite(activeEl.volume)) ? activeEl.volume : 1.0;

        const sig = [
            hasMedia ? 1 : 0,
            playing ? 1 : 0,
            title,
            artist,
            album,
            artUrl,
            location.href || '',
            durationUs,
            Math.round(rate * 1000),
            Math.round(volume * 1000)
        ].join('\x1f');

        if (!force && !fromSeek && sig === lastSig) {
            return;
        }
        lastSig = sig;

        try {
            handler.postMessage(JSON.stringify({
                hasMedia,
                playing,
                title,
                artist,
                album,
                artUrl,
                url: location.href || '',
                durationUs,
                positionUs,
                rate,
                volume,
                seeked: !!fromSeek
            }));
        } catch (_) {}
    };

    window.__cirrusMprisPush = (fromSeek, force) => pushState(!!fromSeek, !!force, null);

    const scheduleSettle = (target) => {
        if (settleTimer) clearTimeout(settleTimer);
        settleTimer = setTimeout(() => {
            settleTimer = 0;
            pushState(false, false, target);
        }, 450);
    };

    const onEvent = (ev) => {
        const t = ev.target;
        if (!isMediaEl(t)) return;
        const isSeek = ev.type === 'seeked';
        const isPlayOrMeta = ev.type === 'play' || ev.type === 'loadedmetadata' || ev.type === 'durationchange';
        const anchorPos = isSeek || ev.type === 'play' || ev.type === 'pause' ||
                          ev.type === 'ended' || ev.type === 'ratechange';
        pushState(isSeek, anchorPos, t);
        if (isPlayOrMeta) {
            scheduleSettle(t);
        }
    };

    const events = [
        'play', 'pause', 'ended',
        'loadedmetadata', 'durationchange',
        'ratechange', 'seeked', 'volumechange'
    ];
    for (let i = 0; i < events.length; ++i) {
        document.addEventListener(events[i], onEvent, { capture: true, passive: true });
    }

    pushState(false, false, null);
})();
)JS";
#endif

constexpr const char* k_introspection_xml = R"XML(
<node>
  <interface name="org.mpris.MediaPlayer2">
    <method name="Raise"/>
    <method name="Quit"/>
    <property name="CanQuit" type="b" access="read"/>
    <property name="CanRaise" type="b" access="read"/>
    <property name="HasTrackList" type="b" access="read"/>
    <property name="Identity" type="s" access="read"/>
    <property name="DesktopEntry" type="s" access="read"/>
    <property name="SupportedUriSchemes" type="as" access="read"/>
    <property name="SupportedMimeTypes" type="as" access="read"/>
  </interface>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="Next"/>
    <method name="Previous"/>
    <method name="Pause"/>
    <method name="PlayPause"/>
    <method name="Stop"/>
    <method name="Play"/>
    <method name="Seek">
      <arg name="Offset" type="x" direction="in"/>
    </method>
    <method name="SetPosition">
      <arg name="TrackId" type="o" direction="in"/>
      <arg name="Position" type="x" direction="in"/>
    </method>
    <signal name="Seeked">
      <arg name="Position" type="x"/>
    </signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Rate" type="d" access="readwrite"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="Volume" type="d" access="readwrite"/>
    <property name="Position" type="x" access="read"/>
    <property name="MinimumRate" type="d" access="read"/>
    <property name="MaximumRate" type="d" access="read"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
    <property name="CanPlay" type="b" access="read"/>
    <property name="CanPause" type="b" access="read"/>
    <property name="CanSeek" type="b" access="read"/>
    <property name="CanControl" type="b" access="read"/>
  </interface>
</node>
)XML";

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
struct MprisEventDto {
    std::optional<bool> hasMedia;
    std::optional<bool> playing;
    std::optional<std::string> title;
    std::optional<std::string> artist;
    std::optional<std::string> album;
    std::optional<std::string> artUrl;
    std::optional<std::string> url;
    std::optional<int64_t> durationUs;
    std::optional<int64_t> positionUs;
    std::optional<double> rate;
    std::optional<double> volume;
    std::optional<bool> seeked;
};

struct RegisteredUcm {
    WebKitUserContentManager* raw_ucm = nullptr;
    orion::gtk::WeakRefWrapper weak_ucm;
    orion::gtk::WeakRefWrapper weak_wv;
    gulong signal_id = 0;
};
#endif

struct MprisMediaState {
    bool has_media = false;
    bool has_top_frame_media = false;
    std::string playback_status = "Stopped";
    std::string title;
    std::string artist;
    std::string album;
    std::string art_url;
    std::string url;
    int64_t duration_us = 0;
    double volume = 1.0;
    double rate = 1.0;

    bool metadata_or_status_changed(const MprisMediaState& other) const {
        return has_media != other.has_media ||
               playback_status != other.playback_status ||
               title != other.title ||
               artist != other.artist ||
               album != other.album ||
               art_url != other.art_url ||
               url != other.url ||
               duration_us != other.duration_us ||
               std::abs(volume - other.volume) > 0.001 ||
               std::abs(rate - other.rate) > 0.001;
    }
};

struct MprisService {
    orion::gtk::WeakRefWrapper app_weak;
    orion::gtk::WeakRefWrapper media_webview_weak;
    orion::gtk::WeakRefWrapper media_window_weak;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    GObject* tracked_media_wv_raw = nullptr;
    WebKitUserScript* user_script = nullptr;
    std::vector<RegisteredUcm> registered_ucms;
#endif

    GDBusConnection* connection = nullptr;
    GDBusNodeInfo* introspection = nullptr;
    guint bus_owner_id = 0;
    guint root_reg_id = 0;
    guint player_reg_id = 0;

    MprisMediaState state;
    int64_t m_last_position_us = 0;
    int64_t m_last_position_timestamp_us = 0;
    double m_rate = 1.0;
};

MprisService* s_service = nullptr;

int64_t
compute_current_position_us(const MprisService* svc)
{
    if (!svc || !svc->state.has_media) {
        return 0;
    }
    int64_t pos = svc->m_last_position_us;
    if (svc->state.playback_status == "Playing" && svc->m_last_position_timestamp_us > 0) {
        const int64_t now_us = g_get_monotonic_time();
        const int64_t elapsed_us = std::max<int64_t>(0, now_us - svc->m_last_position_timestamp_us);
        const double rate = (svc->m_rate > 0.0 && std::isfinite(svc->m_rate)) ? svc->m_rate : 1.0;
        pos += static_cast<int64_t>(static_cast<double>(elapsed_us) * rate);
    }
    if (pos < 0) {
        pos = 0;
    }
    if (svc->state.duration_us > 0 && pos > svc->state.duration_us) {
        pos = svc->state.duration_us;
    }
    return pos;
}

GVariant*
build_metadata_variant(const MprisMediaState& st)
{
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));

    if (st.has_media || !st.title.empty() || !st.url.empty()) {
        g_variant_builder_add(&builder, "{sv}", "mpris:trackid", g_variant_new_object_path(k_track_id_path));
        if (!st.title.empty()) {
            g_variant_builder_add(&builder, "{sv}", "xesam:title", g_variant_new_string(st.title.c_str()));
        }
        if (!st.artist.empty()) {
            const char* artists[2] = { st.artist.c_str(), nullptr };
            g_variant_builder_add(&builder, "{sv}", "xesam:artist", g_variant_new_strv(artists, 1));
        }
        if (!st.album.empty()) {
            g_variant_builder_add(&builder, "{sv}", "xesam:album", g_variant_new_string(st.album.c_str()));
        }
        if (!st.url.empty()) {
            g_variant_builder_add(&builder, "{sv}", "xesam:url", g_variant_new_string(st.url.c_str()));
        }
        if (!st.art_url.empty()) {
            g_variant_builder_add(&builder, "{sv}", "mpris:artUrl", g_variant_new_string(st.art_url.c_str()));
        }
        if (st.duration_us > 0) {
            g_variant_builder_add(&builder, "{sv}", "mpris:length", g_variant_new_int64(st.duration_us));
        }
    }

    return g_variant_builder_end(&builder);
}

void
emit_player_properties_changed(MprisService* svc)
{
    if (!svc || !svc->connection) return;

    GVariantBuilder changed;
    g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&changed, "{sv}", "PlaybackStatus",
        g_variant_new_string(svc->state.playback_status.c_str()));
    g_variant_builder_add(&changed, "{sv}", "Metadata", build_metadata_variant(svc->state));
    g_variant_builder_add(&changed, "{sv}", "Rate", g_variant_new_double(svc->m_rate));
    g_variant_builder_add(&changed, "{sv}", "Volume", g_variant_new_double(svc->state.volume));
    g_variant_builder_add(&changed, "{sv}", "CanPlay", g_variant_new_boolean(svc->state.has_media));
    g_variant_builder_add(&changed, "{sv}", "CanPause", g_variant_new_boolean(svc->state.has_media));
    g_variant_builder_add(&changed, "{sv}", "CanGoNext", g_variant_new_boolean(svc->state.has_media));
    g_variant_builder_add(&changed, "{sv}", "CanGoPrevious", g_variant_new_boolean(svc->state.has_media));
    g_variant_builder_add(&changed, "{sv}", "CanSeek", g_variant_new_boolean(svc->state.has_media));

    GVariantBuilder invalidated;
    g_variant_builder_init(&invalidated, G_VARIANT_TYPE("as"));

    GVariant* params = g_variant_new(
        "(sa{sv}as)",
        k_mpris_player_iface,
        &changed,
        &invalidated);

    g_dbus_connection_emit_signal(
        svc->connection,
        nullptr,
        k_mpris_object_path,
        "org.freedesktop.DBus.Properties",
        "PropertiesChanged",
        params,
        nullptr);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void
emit_seeked_signal(MprisService* svc, int64_t position_us)
{
    if (!svc || !svc->connection) return;
    g_dbus_connection_emit_signal(
        svc->connection,
        nullptr,
        k_mpris_object_path,
        k_mpris_player_iface,
        "Seeked",
        g_variant_new("(x)", static_cast<gint64>(std::max<int64_t>(0, position_us))),
        nullptr);
}

void detach_media_target_and_stop(MprisService* svc, bool publish_stopped);

void
on_tracked_media_wv_disposed(gpointer data, GObject* where_the_object_was)
{
    auto* svc = static_cast<MprisService*>(data);
    if (svc != s_service) return;
    if (svc->tracked_media_wv_raw == where_the_object_was) {
        // GLib automatically removes the weak ref callback before invoking it.
        svc->tracked_media_wv_raw = nullptr;
        detach_media_target_and_stop(svc, /*publish_stopped=*/true);
    }
}

void
set_tracked_media_webview(MprisService* svc, WebKitWebView* wv, MainWindow* win)
{
    if (!svc) return;
    GObject* next_raw = wv ? G_OBJECT(wv) : nullptr;
    if (svc->tracked_media_wv_raw != next_raw) {
        if (svc->tracked_media_wv_raw) {
            g_object_weak_unref(svc->tracked_media_wv_raw, on_tracked_media_wv_disposed, svc);
            svc->tracked_media_wv_raw = nullptr;
        }
        svc->media_webview_weak.reset(next_raw);
        if (next_raw) {
            svc->tracked_media_wv_raw = next_raw;
            g_object_weak_ref(svc->tracked_media_wv_raw, on_tracked_media_wv_disposed, svc);
        }
    }

    if (win) {
        svc->media_window_weak.reset(G_OBJECT(win));
    } else if (wv) {
        if (GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(wv));
            root && MAIN_IS_WINDOW(root)) {
            svc->media_window_weak.reset(G_OBJECT(root));
        }
    } else {
        svc->media_window_weak.reset(nullptr);
    }
}

void
detach_media_target_and_stop(MprisService* svc, bool publish_stopped)
{
    if (!svc) return;
    set_tracked_media_webview(svc, nullptr, nullptr);
    svc->m_last_position_us = 0;
    svc->m_last_position_timestamp_us = 0;
    svc->m_rate = 1.0;

    if (publish_stopped) {
        MprisMediaState empty;
        if (svc->state.metadata_or_status_changed(empty)) {
            svc->state = std::move(empty);
            emit_player_properties_changed(svc);
        } else {
            svc->state = std::move(empty);
        }
    }
}

std::pair<WebKitWebView*, MainWindow*>
find_playing_audio_webview(MprisService* svc, WebKitWebView** out_fallback_wv = nullptr, MainWindow** out_fallback_win = nullptr)
{
    if (out_fallback_wv) *out_fallback_wv = nullptr;
    if (out_fallback_win) *out_fallback_win = nullptr;
    if (!svc) return {nullptr, nullptr};

    auto app_obj = svc->app_weak.lock();
    if (!app_obj) return {nullptr, nullptr};
    GtkApplication* app = GTK_APPLICATION(app_obj.get());

    for (GList* l = gtk_application_get_windows(app); l != nullptr; l = l->next) {
        GtkWidget* w = GTK_WIDGET(l->data);
        if (!MAIN_IS_WINDOW(w)) continue;
        MainWindow* win = MAIN_WINDOW(w);

        if (out_fallback_wv && !*out_fallback_wv) {
            if (OrionWebviewTabContent* cur = main_window_get_current_tab_content(win)) {
                if (WebKitWebView* cur_wv = orion_webview_tab_content_get_webview(cur)) {
                    *out_fallback_wv = cur_wv;
                    if (out_fallback_win) *out_fallback_win = win;
                }
            }
        }

        const auto& tab_views = main_window_get_tab_view_map(win);
        for (const auto& [wid, tv] : tab_views) {
            (void)wid;
            if (!tv) continue;
            AdwTabView* actual = orion_webview_tab_view_get_actual_view(tv);
            if (!actual) continue;
            int n_pages = adw_tab_view_get_n_pages(actual);
            for (int i = 0; i < n_pages; ++i) {
                AdwTabPage* page = adw_tab_view_get_nth_page(actual, i);
                if (!page) continue;
                GtkWidget* child = adw_tab_page_get_child(page);
                if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) continue;
                OrionWebviewTabContent* content =
                    orion_webview_tab_container_get_content(ORION_WEBVIEW_TAB_CONTAINER(child));
                if (!content) continue;
                WebKitWebView* wv = orion_webview_tab_content_get_webview(content);
                if (wv && webkit_web_view_is_playing_audio(wv)) {
                    return {wv, win};
                }
            }
        }
    }

    return {nullptr, nullptr};
}

std::pair<WebKitWebView*, MainWindow*>
find_target_media_webview(MprisService* svc, bool allow_idle_fallback = true)
{
    if (!svc) return {nullptr, nullptr};

    WebKitWebView* active_fallback_wv = nullptr;
    MainWindow* active_fallback_win = nullptr;

    // 1. Prefer any tab currently playing audio across all windows/spaces.
    auto [playing_wv, playing_win] = find_playing_audio_webview(svc, &active_fallback_wv, &active_fallback_win);
    if (playing_wv) {
        set_tracked_media_webview(svc, playing_wv, playing_win);
        return {playing_wv, playing_win};
    }

    // 2. Keep targeting the last tab that was playing media so Pause -> Play resumes it.
    if (auto prev_wv = svc->media_webview_weak.lock()) {
        MainWindow* prev_win = nullptr;
        if (auto pw = svc->media_window_weak.lock()) {
            prev_win = MAIN_WINDOW(pw.get());
        }
        return {WEBKIT_WEB_VIEW(prev_wv.get()), prev_win ? prev_win : active_fallback_win};
    }

    // 3. Fallback to the active tab of the active window only for explicit media commands.
    if (!allow_idle_fallback) {
        return {nullptr, nullptr};
    }
    return {active_fallback_wv, active_fallback_win};
}

void
prune_dead_ucms(MprisService* svc)
{
    if (!svc) return;
    auto it = std::remove_if(
        svc->registered_ucms.begin(),
        svc->registered_ucms.end(),
        [](const RegisteredUcm& entry) {
            return !entry.weak_ucm.lock();
        });
    svc->registered_ucms.erase(it, svc->registered_ucms.end());
}

void
on_mpris_script_message(WebKitUserContentManager* ucm, JSCValue* value, gpointer user_data)
{
    auto* svc = static_cast<MprisService*>(user_data);
    if (!svc || svc != s_service || !value) return;

    const std::string json = orion::jsc::value_to_string(value);
    if (json.empty()) return;

    auto parsed = rfl::json::read<MprisEventDto>(json);
    if (!parsed) return;

    prune_dead_ucms(svc);
    orion::gtk::GObjectPtr source_wv_ref;
    for (const auto& entry : svc->registered_ucms) {
        if (entry.raw_ucm == ucm) {
            source_wv_ref = entry.weak_wv.lock();
            break;
        }
    }
    WebKitWebView* source_wv = source_wv_ref ? WEBKIT_WEB_VIEW(source_wv_ref.get()) : nullptr;

    MprisMediaState next;
    next.has_media = parsed->hasMedia.value_or(false);
    const bool playing = parsed->playing.value_or(false);
    if (playing) {
        next.playback_status = "Playing";
        next.has_media = true;
    } else if (next.has_media) {
        next.playback_status = "Paused";
    } else {
        next.playback_status = "Stopped";
    }
    next.has_top_frame_media = next.has_media;
    next.title = parsed->title.value_or("");
    next.artist = parsed->artist.value_or("");
    next.album = parsed->album.value_or("");
    next.art_url = parsed->artUrl.value_or("");
    next.url = parsed->url.value_or("");
    next.duration_us = std::max<int64_t>(0, parsed->durationUs.value_or(0));
    next.volume = std::clamp(parsed->volume.value_or(1.0), 0.0, 1.0);
    const double raw_rate = parsed->rate.value_or(1.0);
    next.rate = (std::isfinite(raw_rate) && raw_rate > 0.0)
        ? std::clamp(raw_rate, 0.25, 4.0)
        : 1.0;

    const int64_t pos_us = std::max<int64_t>(0, parsed->positionUs.value_or(0));
    const bool is_seeked = parsed->seeked.value_or(false);

    if (playing) {
        if (source_wv) {
            set_tracked_media_webview(svc, source_wv, nullptr);
        }
        svc->m_last_position_us = pos_us;
        svc->m_last_position_timestamp_us = g_get_monotonic_time();
        svc->m_rate = next.rate;

        const bool should_emit = svc->state.metadata_or_status_changed(next);
        svc->state = std::move(next);
        if (should_emit) {
            emit_player_properties_changed(svc);
        }
        if (is_seeked) {
            emit_seeked_signal(svc, svc->m_last_position_us);
        }
        return;
    }

    // Not actively playing: ignore stale pause/stop events if another WebView owns playback.
    if (auto tracked = svc->media_webview_weak.lock()) {
        if (source_wv && tracked.get() != G_OBJECT(source_wv)) {
            return;
        }
    } else if (!next.has_media) {
        detach_media_target_and_stop(svc, /*publish_stopped=*/true);
        return;
    }

    if (!next.has_media) {
        auto [other_wv, other_win] = find_playing_audio_webview(svc);
        if (other_wv && other_wv != source_wv) {
            set_tracked_media_webview(svc, other_wv, other_win);
            return;
        }
        detach_media_target_and_stop(svc, /*publish_stopped=*/true);
        return;
    }

    svc->m_last_position_us = pos_us;
    svc->m_last_position_timestamp_us = g_get_monotonic_time();
    svc->m_rate = next.rate;

    const bool should_emit = svc->state.metadata_or_status_changed(next);
    svc->state = std::move(next);
    if (should_emit) {
        emit_player_properties_changed(svc);
    }
    if (is_seeked) {
        emit_seeked_signal(svc, svc->m_last_position_us);
    }
}

// Registers the script message handler and UserScript once per WebKitUserContentManager.
// Returns true if this UCM was newly registered (and an immediate attach eval was dispatched).
bool
ensure_mpris_script_attached(MprisService* svc, WebKitWebView* wv)
{
    if (!svc || !wv) return false;
    WebKitUserContentManager* ucm = webkit_web_view_get_user_content_manager(wv);
    if (!ucm) return false;

    prune_dead_ucms(svc);
    for (auto& entry : svc->registered_ucms) {
        if (entry.raw_ucm == ucm) {
            entry.weak_wv.reset(G_OBJECT(wv));
            return false;
        }
    }

    if (!svc->user_script) {
        svc->user_script = webkit_user_script_new_for_world(
            k_mpris_observer_js,
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
            k_mpris_script_world,
            nullptr,
            nullptr);
    }

    if (!webkit_user_content_manager_register_script_message_handler(
            ucm, k_mpris_handler_name, k_mpris_script_world)) {
        orion::log_warning("MPRIS2: script message handler '%s' already registered on UCM", k_mpris_handler_name);
    }

    const gulong sig_id = g_signal_connect(
        ucm,
        k_mpris_signal_name,
        G_CALLBACK(on_mpris_script_message),
        svc);

    webkit_user_content_manager_add_script(ucm, svc->user_script);

    RegisteredUcm rec;
    rec.raw_ucm = ucm;
    rec.weak_ucm.reset(G_OBJECT(ucm));
    rec.weak_wv.reset(G_OBJECT(wv));
    rec.signal_id = sig_id;
    svc->registered_ucms.push_back(std::move(rec));

    // One-shot attach on the already-loaded document (future navigations run via UserScript).
    webkit_web_view_evaluate_javascript(
        wv,
        k_mpris_observer_js,
        -1,
        k_mpris_script_world,
        nullptr,
        nullptr,
        nullptr,
        nullptr);
    return true;
}

void
publish_fallback_playing_state_from_webview(MprisService* svc, WebKitWebView* wv)
{
    if (!svc || !wv) return;
    MprisMediaState next = svc->state;
    next.has_media = true;
    next.has_top_frame_media = false;
    next.playback_status = "Playing";
    if (const char* title = webkit_web_view_get_title(wv); title && title[0] != '\0') {
        next.title = title;
    }
    if (const char* uri = webkit_web_view_get_uri(wv); uri && uri[0] != '\0') {
        next.url = uri;
    }
    if (svc->m_last_position_timestamp_us == 0) {
        svc->m_last_position_timestamp_us = g_get_monotonic_time();
    }
    if (svc->state.metadata_or_status_changed(next)) {
        svc->state = std::move(next);
        emit_player_properties_changed(svc);
    }
}

void
dispatch_media_js(MprisService* svc, const std::string& js)
{
    auto [wv, win] = find_target_media_webview(svc);
    (void)win;
    if (!wv) return;
    ensure_mpris_script_attached(svc, wv);
    webkit_web_view_evaluate_javascript(
        wv, js.c_str(), -1, nullptr, nullptr, nullptr, nullptr, nullptr);
}
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

void
handle_root_method_call(
    GDBusConnection*,
    const gchar*,
    const gchar*,
    const gchar*,
    const gchar* method_name,
    GVariant*,
    GDBusMethodInvocation* invocation,
    gpointer user_data)
{
    auto* svc = static_cast<MprisService*>(user_data);
    if (g_strcmp0(method_name, "Raise") == 0) {
        if (auto w = svc->media_window_weak.lock()) {
            gtk_window_present(GTK_WINDOW(w.get()));
        } else if (auto app_obj = svc->app_weak.lock()) {
            if (GtkWindow* active = gtk_application_get_active_window(GTK_APPLICATION(app_obj.get()))) {
                gtk_window_present(active);
            }
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "Quit") == 0) {
        g_dbus_method_invocation_return_value(invocation, nullptr);
        orion_app_quit();
    } else {
        g_dbus_method_invocation_return_error(
            invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
            "Unknown method %s", method_name);
    }
}

GVariant*
handle_root_get_property(
    GDBusConnection*,
    const gchar*,
    const gchar*,
    const gchar*,
    const gchar* property_name,
    GError**,
    gpointer)
{
    if (g_strcmp0(property_name, "CanQuit") == 0) return g_variant_new_boolean(TRUE);
    if (g_strcmp0(property_name, "CanRaise") == 0) return g_variant_new_boolean(TRUE);
    if (g_strcmp0(property_name, "HasTrackList") == 0) return g_variant_new_boolean(FALSE);
    if (g_strcmp0(property_name, "Identity") == 0) return g_variant_new_string(APPLICATION_NAME);
    if (g_strcmp0(property_name, "DesktopEntry") == 0) return g_variant_new_string(APPLICATION_ID);
    if (g_strcmp0(property_name, "SupportedUriSchemes") == 0) {
        const char* schemes[] = { "http", "https", nullptr };
        return g_variant_new_strv(schemes, -1);
    }
    if (g_strcmp0(property_name, "SupportedMimeTypes") == 0) {
        const char* mimes[] = { "audio/mpeg", "audio/ogg", "audio/webm", "video/mp4", "video/webm", nullptr };
        return g_variant_new_strv(mimes, -1);
    }
    return nullptr;
}

void
handle_player_method_call(
    GDBusConnection*,
    const gchar*,
    const gchar*,
    const gchar*,
    const gchar* method_name,
    GVariant* parameters,
    GDBusMethodInvocation* invocation,
    gpointer user_data)
{
    auto* svc = static_cast<MprisService*>(user_data);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (g_strcmp0(method_name, "Play") == 0) {
        dispatch_media_js(svc, R"JS(
            (() => {
                const media = Array.from(document.querySelectorAll('video, audio'));
                const target = media.find(m => m.paused && m.readyState > 0) || media[0];
                if (target) { target.play().catch(() => {}); }
            })();
        )JS");
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "Pause") == 0) {
        dispatch_media_js(svc, R"JS(
            (() => {
                document.querySelectorAll('video, audio').forEach(m => {
                    if (!m.paused) { try { m.pause(); } catch(e) {} }
                });
            })();
        )JS");
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "PlayPause") == 0) {
        dispatch_media_js(svc, R"JS(
            (() => {
                const media = Array.from(document.querySelectorAll('video, audio'));
                const playing = media.find(m => !m.paused && !m.ended);
                if (playing) {
                    playing.pause();
                } else {
                    const target = media.find(m => m.readyState > 0) || media[0];
                    if (target) target.play().catch(() => {});
                }
            })();
        )JS");
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "Stop") == 0) {
        dispatch_media_js(svc, R"JS(
            (() => {
                document.querySelectorAll('video, audio').forEach(m => {
                    try { m.pause(); m.currentTime = 0; } catch(e) {}
                });
            })();
        )JS");
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "Next") == 0) {
        dispatch_media_js(svc, R"JS(
            (() => {
                const selectors = [
                    '.ytp-next-button',
                    '[data-testid="control-button-skip-forward"]',
                    'button[aria-label*="Next" i]',
                    'a[aria-label*="Next" i]',
                    'button[title*="Next" i]'
                ];
                for (const sel of selectors) {
                    const btn = document.querySelector(sel);
                    if (btn && btn.offsetParent !== null) { btn.click(); return; }
                }
                const media = document.querySelector('video, audio');
                if (media && Number.isFinite(media.duration)) {
                    media.currentTime = Math.min(media.duration, media.currentTime + 30);
                }
            })();
        )JS");
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "Previous") == 0) {
        dispatch_media_js(svc, R"JS(
            (() => {
                const selectors = [
                    '.ytp-prev-button',
                    '[data-testid="control-button-skip-back"]',
                    'button[aria-label*="Previous" i]',
                    'a[aria-label*="Previous" i]',
                    'button[title*="Previous" i]'
                ];
                for (const sel of selectors) {
                    const btn = document.querySelector(sel);
                    if (btn && btn.offsetParent !== null) { btn.click(); return; }
                }
                const media = document.querySelector('video, audio');
                if (media) { media.currentTime = 0; }
            })();
        )JS");
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "Seek") == 0) {
        gint64 offset_us = 0;
        g_variant_get(parameters, "(x)", &offset_us);
        svc->m_last_position_us = std::max<int64_t>(0, compute_current_position_us(svc) + offset_us);
        svc->m_last_position_timestamp_us = g_get_monotonic_time();
        double delta_sec = static_cast<double>(offset_us) / 1000000.0;
        dispatch_media_js(svc, std::format(
            "(() => {{ const m = document.querySelector('video, audio'); "
            "if (m) m.currentTime = Math.max(0, m.currentTime + ({:.6f})); }})();",
            delta_sec));
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (g_strcmp0(method_name, "SetPosition") == 0) {
        const gchar* track_id = nullptr;
        gint64 pos_us = 0;
        g_variant_get(parameters, "(&ox)", &track_id, &pos_us);
        svc->m_last_position_us = std::max<int64_t>(0, pos_us);
        svc->m_last_position_timestamp_us = g_get_monotonic_time();
        double pos_sec = std::max(0.0, static_cast<double>(pos_us) / 1000000.0);
        dispatch_media_js(svc, std::format(
            "(() => {{ const m = document.querySelector('video, audio'); "
            "if (m) m.currentTime = {:.6f}; }})();",
            pos_sec));
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else {
        g_dbus_method_invocation_return_error(
            invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
            "Unknown method %s", method_name);
    }
#else
    (void)svc;
    (void)method_name;
    (void)parameters;
    g_dbus_method_invocation_return_value(invocation, nullptr);
#endif
}

GVariant*
handle_player_get_property(
    GDBusConnection*,
    const gchar*,
    const gchar*,
    const gchar*,
    const gchar* property_name,
    GError**,
    gpointer user_data)
{
    auto* svc = static_cast<MprisService*>(user_data);
    if (g_strcmp0(property_name, "PlaybackStatus") == 0) {
        return g_variant_new_string(svc->state.playback_status.c_str());
    }
    if (g_strcmp0(property_name, "Rate") == 0) return g_variant_new_double(svc->m_rate);
    if (g_strcmp0(property_name, "MinimumRate") == 0) return g_variant_new_double(0.25);
    if (g_strcmp0(property_name, "MaximumRate") == 0) return g_variant_new_double(4.0);
    if (g_strcmp0(property_name, "Metadata") == 0) {
        return build_metadata_variant(svc->state);
    }
    if (g_strcmp0(property_name, "Volume") == 0) {
        return g_variant_new_double(svc->state.volume);
    }
    if (g_strcmp0(property_name, "Position") == 0) {
        return g_variant_new_int64(compute_current_position_us(svc));
    }
    if (g_strcmp0(property_name, "CanControl") == 0) return g_variant_new_boolean(TRUE);
    if (g_strcmp0(property_name, "CanPlay") == 0) return g_variant_new_boolean(svc->state.has_media);
    if (g_strcmp0(property_name, "CanPause") == 0) return g_variant_new_boolean(svc->state.has_media);
    if (g_strcmp0(property_name, "CanGoNext") == 0) return g_variant_new_boolean(svc->state.has_media);
    if (g_strcmp0(property_name, "CanGoPrevious") == 0) return g_variant_new_boolean(svc->state.has_media);
    if (g_strcmp0(property_name, "CanSeek") == 0) return g_variant_new_boolean(svc->state.has_media);
    return nullptr;
}

gboolean
handle_player_set_property(
    GDBusConnection*,
    const gchar*,
    const gchar*,
    const gchar*,
    const gchar* property_name,
    GVariant* value,
    GError**,
    gpointer user_data)
{
    auto* svc = static_cast<MprisService*>(user_data);
    if (g_strcmp0(property_name, "Volume") == 0) {
        double vol = std::clamp(g_variant_get_double(value), 0.0, 1.0);
        svc->state.volume = vol;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        dispatch_media_js(svc, std::format(
            "(() => {{ document.querySelectorAll('video, audio').forEach(m => {{ m.volume = {:.4f}; }}); }})();",
            vol));
#endif
        return TRUE;
    }
    if (g_strcmp0(property_name, "Rate") == 0) {
        double rate = std::clamp(g_variant_get_double(value), 0.25, 4.0);
        svc->m_last_position_us = compute_current_position_us(svc);
        svc->m_last_position_timestamp_us = g_get_monotonic_time();
        svc->m_rate = rate;
        svc->state.rate = rate;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        dispatch_media_js(svc, std::format(
            "(() => {{ document.querySelectorAll('video, audio').forEach(m => {{ m.playbackRate = {:.4f}; }}); }})();",
            rate));
#endif
        emit_player_properties_changed(svc);
        return TRUE;
    }
    return FALSE;
}

const GDBusInterfaceVTable k_root_vtable = {
    handle_root_method_call,
    handle_root_get_property,
    nullptr,
    { nullptr },
};

const GDBusInterfaceVTable k_player_vtable = {
    handle_player_method_call,
    handle_player_get_property,
    handle_player_set_property,
    { nullptr },
};

void
on_bus_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data)
{
    auto* svc = static_cast<MprisService*>(user_data);
    if (svc != s_service || !svc->introspection) return;

    svc->connection = G_DBUS_CONNECTION(g_object_ref(connection));

    GError* err = nullptr;
    svc->root_reg_id = g_dbus_connection_register_object(
        connection,
        k_mpris_object_path,
        svc->introspection->interfaces[0],
        &k_root_vtable,
        svc,
        nullptr,
        &err);
    if (err) {
        orion::log_warning("MPRIS2: failed to register root interface: %s", err->message);
        g_error_free(err);
        err = nullptr;
    }

    svc->player_reg_id = g_dbus_connection_register_object(
        connection,
        k_mpris_object_path,
        svc->introspection->interfaces[1],
        &k_player_vtable,
        svc,
        nullptr,
        &err);
    if (err) {
        orion::log_warning("MPRIS2: failed to register player interface: %s", err->message);
        g_error_free(err);
    }

    orion::log_info("MPRIS2: service acquired bus name %s", name);
}

void
on_name_lost(GDBusConnection*, const gchar* name, gpointer)
{
    orion::log_debug("MPRIS2: lost or could not acquire bus name %s", name ? name : "");
}

} // namespace

void
dew_mpris_init(GtkApplication* app)
{
    if (!app || s_service) return;

    GError* err = nullptr;
    GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(k_introspection_xml, &err);
    if (err || !info) {
        orion::log_error("MPRIS2: failed to parse introspection XML: %s", err ? err->message : "unknown");
        if (err) g_error_free(err);
        return;
    }

    auto* svc = new MprisService();
    svc->app_weak.reset(G_OBJECT(app));
    svc->introspection = info;
    s_service = svc;

    svc->bus_owner_id = g_bus_own_name(
        G_BUS_TYPE_SESSION,
        k_mpris_bus_name,
        G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired,
        nullptr,
        on_name_lost,
        svc,
        nullptr);
}

void
dew_mpris_on_webview_audio_changed(GObject* webview_obj)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    MprisService* svc = s_service;
    if (!svc) return;

    WebKitWebView* wv = (webview_obj && WEBKIT_IS_WEB_VIEW(webview_obj))
        ? WEBKIT_WEB_VIEW(webview_obj)
        : nullptr;

    if (wv && webkit_web_view_is_playing_audio(wv)) {
        set_tracked_media_webview(svc, wv, nullptr);
        const bool newly_attached = ensure_mpris_script_attached(svc, wv);
        if (!newly_attached && svc->state.playback_status != "Playing") {
            publish_fallback_playing_state_from_webview(svc, wv);
        }
        return;
    }

    // Check whether another tab is currently playing audio.
    auto [other_wv, other_win] = find_playing_audio_webview(svc);
    if (other_wv) {
        set_tracked_media_webview(svc, other_wv, other_win);
        const bool newly_attached = ensure_mpris_script_attached(svc, other_wv);
        if (!newly_attached && svc->state.playback_status != "Playing") {
            publish_fallback_playing_state_from_webview(svc, other_wv);
        }
        return;
    }

    auto tracked = svc->media_webview_weak.lock();
    if (!tracked) {
        detach_media_target_and_stop(svc, /*publish_stopped=*/true);
        return;
    }

    if (!svc->state.has_top_frame_media && svc->state.playback_status == "Playing") {
        detach_media_target_and_stop(svc, /*publish_stopped=*/true);
        return;
    }

    if (wv && tracked.get() == G_OBJECT(wv)) {
        ensure_mpris_script_attached(svc, wv);
    }
#else
    (void)webview_obj;
#endif
}

void
dew_mpris_shutdown()
{
    MprisService* svc = s_service;
    if (!svc) return;
    s_service = nullptr;

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    set_tracked_media_webview(svc, nullptr, nullptr);
    for (auto& entry : svc->registered_ucms) {
        if (auto ucm_obj = entry.weak_ucm.lock()) {
            auto* ucm = WEBKIT_USER_CONTENT_MANAGER(ucm_obj.get());
            if (entry.signal_id != 0) {
                g_signal_handler_disconnect(ucm, entry.signal_id);
            }
            webkit_user_content_manager_unregister_script_message_handler(
                ucm, k_mpris_handler_name, k_mpris_script_world);
            if (svc->user_script) {
                webkit_user_content_manager_remove_script(ucm, svc->user_script);
            }
        }
    }
    svc->registered_ucms.clear();
    if (svc->user_script) {
        webkit_user_script_unref(svc->user_script);
        svc->user_script = nullptr;
    }
#endif

    if (svc->connection) {
        if (svc->root_reg_id != 0) {
            g_dbus_connection_unregister_object(svc->connection, svc->root_reg_id);
            svc->root_reg_id = 0;
        }
        if (svc->player_reg_id != 0) {
            g_dbus_connection_unregister_object(svc->connection, svc->player_reg_id);
            svc->player_reg_id = 0;
        }
        g_object_unref(svc->connection);
        svc->connection = nullptr;
    }
    if (svc->bus_owner_id != 0) {
        g_bus_unown_name(svc->bus_owner_id);
        svc->bus_owner_id = 0;
    }
    if (svc->introspection) {
        g_dbus_node_info_unref(svc->introspection);
        svc->introspection = nullptr;
    }

    delete svc;
}
