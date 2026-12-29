#define ENABLE_VERBOSE_LOGS 0

#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <adwaita.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "search_recommendations.h"
#include "start_page_settings_popover.h"
#include "util/design_util.h"
#include "util/dialog_util.h"
#include "util/favorites_util.h"
#include "util/favicon_util.h"
#include "util/image_util.h"
#include "util/ref_util.h"
#include "util/search_engines.h"
#include "util/variant_util.h"
#include "window/main_window/orion_window_iface.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

namespace {

struct StartPageState {
    bool show_clock = true;
    bool show_search_bar = false;
    bool show_favorites = true;
    bool show_frequently_visited = true;
    bool show_reading_list = false;
    bool show_privacy_summary = false;
    orion::settings::StartPageBackgroundStyle background_style = orion::settings::StartPageBackgroundStyle::wallpaper_preset;
    std::string wallpaper_preset = "dynamic";
    std::string background_image_path;
    int64_t background_blur = 0;
    int64_t background_dim = 20;
    orion::settings::StartPageSpacing spacing = orion::settings::StartPageSpacing::comfortable;
    orion::settings::StartPageTileSize tile_size = orion::settings::StartPageTileSize::medium;
    int64_t favorites_columns = 6;
    orion::settings::StartPageAlignment vertical_alignment = orion::settings::StartPageAlignment::centered;
    orion::settings::SearchEngine search_engine = orion::settings::SearchEngine::google;
    bool content_blockers_enabled = true;
    bool tracking_prevention_enabled = true;
};

struct CachedTopSite {
    std::string host;
    std::string best_url;
    int64_t count = 0;
};

struct TopSitesCacheEntry {
    std::vector<CachedTopSite> items;
    int64_t updated_monotonic_us = 0;
    bool valid = false;
};

constexpr int64_t kTopSitesCacheTtlUs = 60LL * 1000LL * 1000LL;

struct CppData {
    orion::ProfileId profile_id{0};
    orion::BookmarkFolderId favorites_folder_id{0};
    StartPageState state;
    std::string instance_css_class;
    std::string loaded_bg_image_path;
    int64_t loaded_bg_blur = -1;
    bool has_favorites = false;
    bool has_top_sites = false;
    bool settings_loaded = false;
    bool needs_refresh = false;
    bool layout_dirty = false;
    bool bg_dirty = false;
    bool favorites_dirty = false;
    bool top_sites_dirty = false;
    bool reading_list_dirty = false;
    bool privacy_dirty = false;

    orion::ObserverId settings_observer{};
    orion::ObserverId bookmarks_observer{};
    orion::ObserverId history_observer{};
    orion::ObserverId reading_list_observer{};

    uint64_t favorites_gen = 0;
    uint64_t top_sites_gen = 0;
    uint64_t reading_list_gen = 0;
    uint64_t privacy_gen = 0;
};

std::atomic<uint64_t> g_instance_counter{0};
std::unordered_map<int64_t, TopSitesCacheEntry> g_top_sites_cache;
std::unordered_map<int64_t, StartPageState> g_cached_start_page_state;

struct CustomTexEntry {
    GdkTexture* texture = nullptr;
    int64_t mtime_ticks = 0;
    uint64_t last_used = 0;
};

struct PreblurredTexEntry {
    GdkTexture* texture = nullptr;
    uint64_t last_used = 0;
};

std::unordered_map<std::string, CustomTexEntry> g_custom_wallpaper_cache;
uint64_t g_custom_wallpaper_seq = 0;
std::unordered_map<std::string, GdkTexture*> g_builtin_wallpaper_cache;
std::unordered_map<std::string, PreblurredTexEntry> g_preblurred_wallpaper_cache;
uint64_t g_preblurred_wallpaper_seq = 0;

void
clear_start_page_wallpaper_caches()
{
    for (auto& [key, entry] : g_custom_wallpaper_cache) {
        (void)key;
        g_clear_object(&entry.texture);
    }
    g_custom_wallpaper_cache.clear();

    for (auto& [key, tex] : g_builtin_wallpaper_cache) {
        (void)key;
        g_clear_object(&tex);
    }
    g_builtin_wallpaper_cache.clear();

    for (auto& [key, entry] : g_preblurred_wallpaper_cache) {
        (void)key;
        g_clear_object(&entry.texture);
    }
    g_preblurred_wallpaper_cache.clear();
}

void
on_low_memory_warning(GMemoryMonitor* /*monitor*/, GMemoryMonitorWarningLevel /*level*/, gpointer /*user_data*/)
{
    clear_start_page_wallpaper_caches();
}

void
ensure_memory_monitor_connected()
{
    static GMemoryMonitor* s_monitor = nullptr;
    if (s_monitor) {
        return;
    }
    s_monitor = g_memory_monitor_dup_default();
    if (s_monitor) {
        g_signal_connect(s_monitor, "low-memory-warning", G_CALLBACK(on_low_memory_warning), nullptr);
    }
}

GdkTexture*
texture_from_pixbuf(GdkPixbuf* pb)
{
    if (!pb) return nullptr;
    const int w = gdk_pixbuf_get_width(pb);
    const int h = gdk_pixbuf_get_height(pb);
    const int n_ch = gdk_pixbuf_get_n_channels(pb);
    const int bps = gdk_pixbuf_get_bits_per_sample(pb);
    const int src_stride = gdk_pixbuf_get_rowstride(pb);
    if (w <= 0 || h <= 0 || bps != 8 || (n_ch != 3 && n_ch != 4) || src_stride < w * n_ch) {
        return nullptr;
    }
    const guchar* src = gdk_pixbuf_read_pixels(pb);
    if (!src) return nullptr;

    const gsize row_bytes = static_cast<gsize>(w) * static_cast<gsize>(n_ch);
    const gsize total_bytes = row_bytes * static_cast<gsize>(h);
    auto* dst = static_cast<guchar*>(g_malloc(total_bytes));
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            dst + static_cast<gsize>(y) * row_bytes,
            src + static_cast<gsize>(y) * static_cast<gsize>(src_stride),
            row_bytes);
    }
    GBytes* bytes = g_bytes_new_take(dst, total_bytes);
    const GdkMemoryFormat fmt = (n_ch == 4) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    GdkTexture* tex = gdk_memory_texture_new(w, h, fmt, bytes, row_bytes);
    g_bytes_unref(bytes);
    return tex;
}

GdkTexture*
get_cached_custom_wallpaper_texture(const std::string& path, int64_t* out_mtime_ticks = nullptr)
{
    if (path.empty()) return nullptr;

    std::error_code ec;
    auto mtime = std::filesystem::last_write_time(path, ec);
    const int64_t mtime_ticks = ec ? 0 : static_cast<int64_t>(mtime.time_since_epoch().count());
    if (out_mtime_ticks) {
        *out_mtime_ticks = mtime_ticks;
    }

    auto it = g_custom_wallpaper_cache.find(path);
    if (it != g_custom_wallpaper_cache.end() && it->second.mtime_ticks == mtime_ticks && it->second.texture) {
        it->second.last_used = ++g_custom_wallpaper_seq;
        return it->second.texture;
    }

    // Downscale oversized custom wallpapers to <= 1920x1080 in-process via libwebp/libjpeg/png
    // to cap RAM and avoid spawning glycin-image-rs + bwrap daemons.
    constexpr int kMaxWallpaperW = 1920;
    constexpr int kMaxWallpaperH = 1080;
    GError* err = nullptr;
    GdkTexture* tex = orion::gtk::load_scaled_texture_in_process(path.c_str(), kMaxWallpaperW, kMaxWallpaperH);
    if (!tex) {
        int orig_w = 0;
        int orig_h = 0;
        GdkPixbuf* pb = nullptr;
        if (gdk_pixbuf_get_file_info(path.c_str(), &orig_w, &orig_h) != nullptr &&
            orig_w > 0 && orig_h > 0 && orig_w <= kMaxWallpaperW && orig_h <= kMaxWallpaperH) {
            pb = gdk_pixbuf_new_from_file(path.c_str(), &err);
        } else {
            pb = gdk_pixbuf_new_from_file_at_scale(path.c_str(), kMaxWallpaperW, kMaxWallpaperH, TRUE, &err);
        }

        if (pb) {
            GdkPixbuf* oriented = gdk_pixbuf_apply_embedded_orientation(pb);
            g_object_unref(pb);
            if (oriented) {
                tex = texture_from_pixbuf(oriented);
                g_object_unref(oriented);
            }
        } else {
            g_clear_error(&err);
            // Fallback for formats not supported above (e.g. AVIF / HEIF / JXL).
            GFile* file = g_file_new_for_path(path.c_str());
            tex = gdk_texture_new_from_file(file, &err);
            g_object_unref(file);
        }
    }

    if (!tex) {
        if (err) {
            orion::log_warning("StartPage: failed to load background image '%s': %s",
                path.c_str(), err->message);
            g_error_free(err);
        }
        return nullptr;
    }
    if (err) {
        g_clear_error(&err);
    }

    if (it != g_custom_wallpaper_cache.end()) {
        g_clear_object(&it->second.texture);
        it->second.texture = tex;
        it->second.mtime_ticks = mtime_ticks;
        it->second.last_used = ++g_custom_wallpaper_seq;
        return tex;
    }

    if (g_custom_wallpaper_cache.size() >= 2) {
        auto oldest = g_custom_wallpaper_cache.begin();
        for (auto cur = g_custom_wallpaper_cache.begin(); cur != g_custom_wallpaper_cache.end(); ++cur) {
            if (cur->second.last_used < oldest->second.last_used) {
                oldest = cur;
            }
        }
        g_clear_object(&oldest->second.texture);
        g_custom_wallpaper_cache.erase(oldest);
    }

    g_custom_wallpaper_cache.emplace(path, CustomTexEntry{tex, mtime_ticks, ++g_custom_wallpaper_seq});
    return tex;
}

void
separable_box_blur_pass(
    const guchar* src,
    guchar* tmp,
    guchar* dst,
    int w,
    int h,
    int radius)
{
    const int win = 2 * radius + 1;
    const int half_win = win / 2;
    const int row_stride = w * 4;

    // Horizontal pass (src -> tmp) with edge clamping
    for (int y = 0; y < h; ++y) {
        const guchar* srow = src + y * row_stride;
        guchar* drow = tmp + y * row_stride;
        int sum[4] = {0, 0, 0, 0};
        for (int c = 0; c < 4; ++c) {
            sum[c] = (radius + 1) * static_cast<int>(srow[c]);
        }
        for (int k = 1; k <= radius; ++k) {
            const int idx = std::min(k, w - 1) * 4;
            for (int c = 0; c < 4; ++c) {
                sum[c] += static_cast<int>(srow[idx + c]);
            }
        }
        for (int x = 0; x < w; ++x) {
            const int out_idx = x * 4;
            for (int c = 0; c < 4; ++c) {
                drow[out_idx + c] = static_cast<guchar>((sum[c] + half_win) / win);
            }
            const int add_idx = std::min(x + radius + 1, w - 1) * 4;
            const int rem_idx = std::max(x - radius, 0) * 4;
            for (int c = 0; c < 4; ++c) {
                sum[c] += static_cast<int>(srow[add_idx + c]) - static_cast<int>(srow[rem_idx + c]);
            }
        }
    }

    // Vertical pass (tmp -> dst) with edge clamping
    for (int x = 0; x < w; ++x) {
        const int col = x * 4;
        int sum[4] = {0, 0, 0, 0};
        for (int c = 0; c < 4; ++c) {
            sum[c] = (radius + 1) * static_cast<int>(tmp[col + c]);
        }
        for (int k = 1; k <= radius; ++k) {
            const int row = std::min(k, h - 1) * row_stride + col;
            for (int c = 0; c < 4; ++c) {
                sum[c] += static_cast<int>(tmp[row + c]);
            }
        }
        for (int y = 0; y < h; ++y) {
            const int out_idx = y * row_stride + col;
            for (int c = 0; c < 4; ++c) {
                dst[out_idx + c] = static_cast<guchar>((sum[c] + half_win) / win);
            }
            const int add_row = std::min(y + radius + 1, h - 1) * row_stride + col;
            const int rem_row = std::max(y - radius, 0) * row_stride + col;
            for (int c = 0; c < 4; ++c) {
                sum[c] += static_cast<int>(tmp[add_row + c]) - static_cast<int>(tmp[rem_row + c]);
            }
        }
    }
}

GdkTexture*
get_preblurred_wallpaper_texture(const std::string& source_key, GdkTexture* source_tex, int64_t blur_px)
{
    if (!source_tex || blur_px <= 0) {
        return source_tex;
    }

    const std::string cache_key = source_key + "#" + std::to_string(blur_px);
    auto it = g_preblurred_wallpaper_cache.find(cache_key);
    if (it != g_preblurred_wallpaper_cache.end() && it->second.texture) {
        it->second.last_used = ++g_preblurred_wallpaper_seq;
        return it->second.texture;
    }

    const int src_w = gdk_texture_get_width(source_tex);
    const int src_h = gdk_texture_get_height(source_tex);
    if (src_w <= 0 || src_h <= 0) {
        return source_tex;
    }

    constexpr int kMaxBlurW = 480;
    constexpr int kMaxBlurH = 270;
    int dst_w = src_w;
    int dst_h = src_h;
    if (dst_w > kMaxBlurW || dst_h > kMaxBlurH) {
        const double scale = std::min(
            static_cast<double>(kMaxBlurW) / static_cast<double>(dst_w),
            static_cast<double>(kMaxBlurH) / static_cast<double>(dst_h));
        dst_w = std::max(1, static_cast<int>(std::lround(static_cast<double>(dst_w) * scale)));
        dst_h = std::max(1, static_cast<int>(std::lround(static_cast<double>(dst_h) * scale)));
    }

    const gsize src_stride = static_cast<gsize>(src_w) * 4u;
    std::vector<guchar> src_pixels(src_stride * static_cast<gsize>(src_h));
    gdk_texture_download(source_tex, src_pixels.data(), src_stride);

    const gsize dst_stride = static_cast<gsize>(dst_w) * 4u;
    const gsize dst_bytes = dst_stride * static_cast<gsize>(dst_h);
    std::vector<guchar> buf_a(dst_bytes);
    if (dst_w == src_w && dst_h == src_h) {
        std::memcpy(buf_a.data(), src_pixels.data(), dst_bytes);
    } else {
        // Bilinear downscale into 480x270 working buffer
        for (int y = 0; y < dst_h; ++y) {
            const double fy = (static_cast<double>(y) + 0.5) * static_cast<double>(src_h) / static_cast<double>(dst_h) - 0.5;
            const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, src_h - 1);
            const int y1 = std::min(y0 + 1, src_h - 1);
            const double wy = std::clamp(fy - static_cast<double>(y0), 0.0, 1.0);
            const guchar* row0 = src_pixels.data() + static_cast<gsize>(y0) * src_stride;
            const guchar* row1 = src_pixels.data() + static_cast<gsize>(y1) * src_stride;
            guchar* out_row = buf_a.data() + static_cast<gsize>(y) * dst_stride;

            for (int x = 0; x < dst_w; ++x) {
                const double fx = (static_cast<double>(x) + 0.5) * static_cast<double>(src_w) / static_cast<double>(dst_w) - 0.5;
                const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, src_w - 1);
                const int x1 = std::min(x0 + 1, src_w - 1);
                const double wx = std::clamp(fx - static_cast<double>(x0), 0.0, 1.0);
                const double w00 = (1.0 - wx) * (1.0 - wy);
                const double w10 = wx * (1.0 - wy);
                const double w01 = (1.0 - wx) * wy;
                const double w11 = wx * wy;
                const int o00 = x0 * 4;
                const int o10 = x1 * 4;
                const int oo = x * 4;
                for (int c = 0; c < 4; ++c) {
                    const double v =
                        w00 * static_cast<double>(row0[o00 + c]) +
                        w10 * static_cast<double>(row0[o10 + c]) +
                        w01 * static_cast<double>(row1[o00 + c]) +
                        w11 * static_cast<double>(row1[o10 + c]);
                    out_row[oo + c] = static_cast<guchar>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
                }
            }
        }
    }

    // 2-pass separable box blur on downscaled pixels (<1ms, zero live GPU blur per frame)
    const int radius = std::clamp(static_cast<int>(std::lround(static_cast<double>(blur_px) * 0.45)), 1, 24);
    std::vector<guchar> tmp(dst_bytes);
    auto* out_pixels = static_cast<guchar*>(g_malloc(dst_bytes));
    separable_box_blur_pass(buf_a.data(), tmp.data(), out_pixels, dst_w, dst_h, radius);
    separable_box_blur_pass(out_pixels, tmp.data(), buf_a.data(), dst_w, dst_h, radius);
    std::memcpy(out_pixels, buf_a.data(), dst_bytes);

    GBytes* bytes = g_bytes_new_take(out_pixels, dst_bytes);
    GdkTexture* blurred = gdk_memory_texture_new(dst_w, dst_h, GDK_MEMORY_DEFAULT, bytes, dst_stride);
    g_bytes_unref(bytes);
    if (!blurred) {
        return source_tex;
    }

    if (g_preblurred_wallpaper_cache.size() >= 2) {
        auto oldest = g_preblurred_wallpaper_cache.begin();
        for (auto cur = g_preblurred_wallpaper_cache.begin(); cur != g_preblurred_wallpaper_cache.end(); ++cur) {
            if (cur->second.last_used < oldest->second.last_used) {
                oldest = cur;
            }
        }
        g_clear_object(&oldest->second.texture);
        g_preblurred_wallpaper_cache.erase(oldest);
    }

    g_preblurred_wallpaper_cache.emplace(cache_key, PreblurredTexEntry{blurred, ++g_preblurred_wallpaper_seq});
    return blurred;
}

bool
apply_start_page_setting_kv(
    StartPageState& st,
    std::string_view key,
    const std::string& raw_value,
    bool* bg_changed = nullptr,
    bool* layout_changed = nullptr)
{
    auto mark_bg = [&]() {
        if (bg_changed) *bg_changed = true;
    };
    auto mark_layout = [&]() {
        if (layout_changed) *layout_changed = true;
    };

    if (key == orion::settings::start_page::show_clock.key()) {
        bool v = st.show_clock;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.show_clock = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::show_search_bar.key()) {
        bool v = st.show_search_bar;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.show_search_bar = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::show_favorites.key()) {
        bool v = st.show_favorites;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.show_favorites = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::show_frequently_visited.key()) {
        bool v = st.show_frequently_visited;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.show_frequently_visited = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::show_reading_list.key()) {
        bool v = st.show_reading_list;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.show_reading_list = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::show_privacy_summary.key()) {
        bool v = st.show_privacy_summary;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.show_privacy_summary = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::background_style.key()) {
        auto v = st.background_style;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.background_style = v;
            mark_bg();
            return true;
        }
    } else if (key == orion::settings::start_page::wallpaper_preset.key()) {
        st.wallpaper_preset = raw_value.empty() ? "dynamic" : raw_value;
        mark_bg();
        return true;
    } else if (key == orion::settings::start_page::background_image_path.key()) {
        st.background_image_path = raw_value;
        mark_bg();
        return true;
    } else if (key == orion::settings::start_page::background_blur.key()) {
        int64_t v = st.background_blur;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.background_blur = v;
            mark_bg();
            return true;
        }
    } else if (key == orion::settings::start_page::background_dim.key()) {
        int64_t v = st.background_dim;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.background_dim = v;
            mark_bg();
            return true;
        }
    } else if (key == orion::settings::start_page::spacing.key()) {
        auto v = st.spacing;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.spacing = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::tile_size.key()) {
        auto v = st.tile_size;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.tile_size = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::favorites_columns.key()) {
        int64_t v = st.favorites_columns;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.favorites_columns = v;
            mark_layout();
            return true;
        }
    } else if (key == orion::settings::start_page::vertical_alignment.key()) {
        auto v = st.vertical_alignment;
        if (!orion::settings::unmarshal_value(raw_value, &v)) {
            st.vertical_alignment = v;
            mark_layout();
            return true;
        }
    }
    return false;
}

const char*
search_engine_display_name(orion::settings::SearchEngine engine)
{
    switch (engine) {
        case orion::settings::SearchEngine::kagi:       return "Kagi";
        case orion::settings::SearchEngine::google:     return "Google";
        case orion::settings::SearchEngine::bing:       return "Bing";
        case orion::settings::SearchEngine::yandex:     return "Yandex";
        case orion::settings::SearchEngine::duckduckgo: return "DuckDuckGo";
        case orion::settings::SearchEngine::startpage:  return "Startpage";
        case orion::settings::SearchEngine::brave:      return "Brave";
        case orion::settings::SearchEngine::ecosia:     return "Ecosia";
        case orion::settings::SearchEngine::yahoo:      return "Yahoo";
        case orion::settings::SearchEngine::baidu:      return "Baidu";
        case orion::settings::SearchEngine::qwant:      return "Qwant";
        case orion::settings::SearchEngine::mojeek:     return "Mojeek";
        case orion::settings::SearchEngine::you_com:    return "You.com";
        default:                                        return "Search";
    }
}

std::string
trim_whitespace(std::string_view input)
{
    size_t start = input.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return "";
    size_t end = input.find_last_not_of(" \t\r\n");
    return std::string(input.substr(start, end - start + 1));
}

bool
looks_like_direct_url(const std::string& trimmed)
{
    if (trimmed.empty()) return false;
    if (trimmed.find("://") != std::string::npos) return true;
    if (trimmed.rfind("about:", 0) == 0 || trimmed.rfind("orion:", 0) == 0 || trimmed.rfind("file:", 0) == 0) {
        return true;
    }
    if (trimmed.find(' ') != std::string::npos) return false;
    if (trimmed == "localhost" || trimmed.rfind("localhost:", 0) == 0 || trimmed.rfind("localhost/", 0) == 0) {
        return true;
    }
    auto dot = trimmed.find('.');
    return dot != std::string::npos && dot > 0 && dot + 1 < trimmed.size();
}

void
clear_flowbox(GtkFlowBox* box)
{
    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(box))) {
        gtk_flow_box_remove(box, child);
    }
}

void
clear_box(GtkBox* box)
{
    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(box))) {
        gtk_box_remove(box, child);
    }
}

int
icon_pixel_size_for_tile(orion::settings::StartPageTileSize sz)
{
    switch (sz) {
        case orion::settings::StartPageTileSize::small: return 26;
        case orion::settings::StartPageTileSize::large: return 40;
        case orion::settings::StartPageTileSize::medium:
        default: return 32;
    }
}

int
tile_box_size_for_tile(orion::settings::StartPageTileSize sz)
{
    switch (sz) {
        case orion::settings::StartPageTileSize::small: return 50;
        case orion::settings::StartPageTileSize::large: return 72;
        case orion::settings::StartPageTileSize::medium:
        default: return 60;
    }
}

int
monogram_pixel_size_for_icon(int icon_px)
{
    if (icon_px <= 22) return 13;
    if (icon_px <= 26) return 18;
    if (icon_px >= 38) return 26;
    return 22;
}

bool
widget_is_in_css_class_ancestor(GtkWidget* widget, const char* css_class)
{
    for (GtkWidget* w = widget; w != nullptr; w = gtk_widget_get_parent(w)) {
        if (gtk_widget_has_css_class(w, css_class)) {
            return true;
        }
    }
    return false;
}

} // namespace

GdkTexture*
start_page_get_cached_wallpaper_texture(const char* resource_path)
{
    if (!resource_path || !*resource_path) return nullptr;
    std::string key(resource_path);
    auto it = g_builtin_wallpaper_cache.find(key);
    if (it != g_builtin_wallpaper_cache.end()) {
        return it->second;
    }
    GdkTexture* tex = nullptr;
    if (GBytes* res_bytes = g_resources_lookup_data(resource_path, G_RESOURCE_LOOKUP_FLAGS_NONE, nullptr)) {
        gsize len = 0;
        const auto* raw = static_cast<const uint8_t*>(g_bytes_get_data(res_bytes, &len));
        tex = orion::gtk::load_scaled_texture_from_bytes_in_process(raw, len, 1920, 1080);
        g_bytes_unref(res_bytes);
    }
    if (!tex) {
        tex = gdk_texture_new_from_resource(resource_path);
    }
    if (tex) {
        g_builtin_wallpaper_cache.emplace(std::move(key), tex);
    }
    return tex;
}

struct _SearchRecommendations
{
    GtkBox parent;

    GtkPicture* sp_bg_picture;
    GtkBox* sp_bg_scrim;
    GtkBox* sp_outer_box;
    GtkBox* sp_sections_box;
    GtkBox* private_browsing_info_box;
    GtkBox* clock_section;
    GtkLabel* clock_time_label;
    GtkLabel* clock_greeting_label;
    AdwClamp* search_section;
    GtkEntry* quick_search_entry;
    GtkLabel* search_engine_badge;
    GtkBox* favorites_section;
    GtkFlowBox* favorites_flowbox;
    GtkBox* frequently_visited_section;
    GtkFlowBox* top_sites_flowbox;
    GtkLabel* top_sites_empty_label;
    GtkBox* reading_list_section;
    GtkFlowBox* reading_list_flowbox;
    GtkLabel* reading_list_empty_label;
    GtkBox* privacy_section;
    GtkLabel* privacy_headline_label;
    GtkLabel* privacy_subtitle_label;
    GtkBox* privacy_chips_box;
    GtkLabel* privacy_blocker_badge;
    GtkLabel* privacy_itp_badge;
    GtkBox* overlay_box;

    GtkPopover* show_preferences_popover;
    GtkPopover* active_context_popover;
    GtkCssProvider* bg_css_provider;
    guint clock_timer_id;
    gboolean compact_popover_mode;
    gboolean observers_attached;

    CppData cpp_data;
};

G_DEFINE_TYPE(SearchRecommendations, search_recommendations, GTK_TYPE_BOX)

enum {
    LINK_CLICKED_SIGNAL,
    N_SIGNALS
};

static guint signals[N_SIGNALS] = {};

static void refresh_favorites(SearchRecommendations* self);
static void refresh_top_sites(SearchRecommendations* self, bool force_refresh = false);
static void refresh_reading_list(SearchRecommendations* self);
static void refresh_privacy_report(SearchRecommendations* self);
static void apply_layout_and_visibility(SearchRecommendations* self);
static void apply_background(SearchRecommendations* self);

static void
open_url_in_window(SearchRecommendations* self, const std::string& url, bool new_tab)
{
    if (url.empty()) return;
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !G_IS_ACTION_GROUP(root)) return;

    orion::gtk::VariantWrapper target(url);
    g_action_group_activate_action(
        G_ACTION_GROUP(root),
        new_tab ? "open-uri-in-new-tab" : "open-uri-in-current-tab",
        target.get()
    );
    g_signal_emit(self, signals[LINK_CLICKED_SIGNAL], 0);
}

static void
update_clock_display(SearchRecommendations* self)
{
    GDateTime* now = g_date_time_new_now_local();
    if (!now) return;
    defer([now] { g_date_time_unref(now); });

    char* time_str = g_date_time_format(now, "%H:%M");
    if (time_str) {
        gtk_label_set_label(self->clock_time_label, time_str);
        g_free(time_str);
    }

    int hour = g_date_time_get_hour(now);
    const char* greeting = _("Good evening");
    if (hour >= 5 && hour < 12) {
        greeting = _("Good morning");
    } else if (hour >= 12 && hour < 18) {
        greeting = _("Good afternoon");
    } else if (hour >= 18 && hour < 22) {
        greeting = _("Good evening");
    } else {
        greeting = _("Good night");
    }

    char* date_str = g_date_time_format(now, "%A, %b %-d");
    std::string full = date_str
        ? std::format("{} · {}", greeting, date_str)
        : std::string(greeting);
    if (date_str) g_free(date_str);

    gtk_label_set_label(self->clock_greeting_label, full.c_str());
}

static void
apply_background(SearchRecommendations* self)
{
    if (!self->cpp_data.settings_loaded) {
        return;
    }

    static constexpr const char* kBgClasses[] = {
        "sp-bg-solid",
        "sp-bg-grid",
        "sp-bg-noise",
        "sp-bg-gradient",
        "sp-bg-image",
        "sp-bg-preset",
        "sp-wp-cirrus-aurora",
        "sp-wp-pearl-mist",
        "sp-wp-nordic-fjord",
        "sp-wp-golden-dusk",
        "sp-wp-alpine-pine",
        "sp-wp-midnight-ink",
    };
    for (const char* cls : kBgClasses) {
        gtk_widget_remove_css_class(GTK_WIDGET(self), cls);
    }

    if (self->compact_popover_mode) {
        gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-solid");
        gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_picture), FALSE);
        gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_scrim), FALSE);
        return;
    }

    const auto& st = self->cpp_data.state;
    const bool is_dark = adw_style_manager_get_dark(adw_style_manager_get_default());
    bool show_image = false;
    std::string resource_path;

    switch (st.background_style) {
        case orion::settings::StartPageBackgroundStyle::subtle_grid:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-grid");
            break;
        case orion::settings::StartPageBackgroundStyle::subtle_noise:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-noise");
            break;
        case orion::settings::StartPageBackgroundStyle::subtle_gradient:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-gradient");
            break;
        case orion::settings::StartPageBackgroundStyle::custom_image:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-image");
            show_image = !st.background_image_path.empty();
            break;
        case orion::settings::StartPageBackgroundStyle::wallpaper_preset: {
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-preset");
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-image");
            const std::string& p = st.wallpaper_preset;
            const char* file_slug = nullptr;
            if (p == "alpine-morning") {
                file_slug = "alpine-morning.jpg";
            } else if (p == "sierra-twilight" || p == "tahoe-twilight") {
                file_slug = "sierra-twilight.jpg";
            } else if (p == "pacific-coast" || p == "golden-dusk") {
                file_slug = "pacific-coast.jpg";
            } else if (p == "sierra-dunes" || p == "pearl-mist") {
                file_slug = "sierra-dunes.jpg";
            } else if (p == "nordic-fjord" || p == "midnight-ink") {
                file_slug = "nordic-fjord.jpg";
            } else if (p == "redwood-mist" || p == "alpine-pine") {
                file_slug = "redwood-mist.jpg";
            } else {
                // "dynamic" default: Sierra Twilight in Dark Mode, Alpine Morning in Light Mode
                file_slug = is_dark ? "sierra-twilight.jpg" : "alpine-morning.jpg";
            }
            resource_path = std::string(GRESOURCE_PREFIX "/wallpapers/") + file_slug;
            show_image = true;
            break;
        }
        case orion::settings::StartPageBackgroundStyle::solid:
        case orion::settings::StartPageBackgroundStyle::not_set:
        default:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-solid");
            break;
    }

    const int64_t blur = std::clamp<int64_t>(st.background_blur, 0, 24);

    if (show_image) {
        if (!resource_path.empty()) {
            const std::string cache_key = "res:" + resource_path;
            if (self->cpp_data.loaded_bg_image_path != cache_key ||
                self->cpp_data.loaded_bg_blur != blur) {
                GdkTexture* base_tex = start_page_get_cached_wallpaper_texture(resource_path.c_str());
                GdkTexture* display_tex = (base_tex && blur > 0)
                    ? get_preblurred_wallpaper_texture(cache_key, base_tex, blur)
                    : base_tex;
                if (display_tex) {
                    gtk_picture_set_paintable(self->sp_bg_picture, GDK_PAINTABLE(display_tex));
                    self->cpp_data.loaded_bg_image_path = cache_key;
                    self->cpp_data.loaded_bg_blur = blur;
                } else {
                    gtk_picture_set_paintable(self->sp_bg_picture, nullptr);
                    self->cpp_data.loaded_bg_image_path.clear();
                    self->cpp_data.loaded_bg_blur = -1;
                    show_image = false;
                }
            }
        } else if (self->cpp_data.loaded_bg_image_path != st.background_image_path ||
                   self->cpp_data.loaded_bg_blur != blur) {
            int64_t mtime_ticks = 0;
            GdkTexture* base_tex = get_cached_custom_wallpaper_texture(st.background_image_path, &mtime_ticks);
            GdkTexture* display_tex = base_tex;
            if (base_tex && blur > 0) {
                const std::string blur_source_key =
                    "file:" + st.background_image_path + "@" + std::to_string(mtime_ticks);
                display_tex = get_preblurred_wallpaper_texture(blur_source_key, base_tex, blur);
            }
            if (display_tex) {
                gtk_picture_set_paintable(self->sp_bg_picture, GDK_PAINTABLE(display_tex));
                self->cpp_data.loaded_bg_image_path = st.background_image_path;
                self->cpp_data.loaded_bg_blur = blur;
            } else {
                gtk_picture_set_paintable(self->sp_bg_picture, nullptr);
                self->cpp_data.loaded_bg_image_path.clear();
                self->cpp_data.loaded_bg_blur = -1;
                show_image = false;
            }
        }
    }

    gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_picture), show_image);
    gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_scrim), show_image);

    if (self->bg_css_provider && !self->cpp_data.instance_css_class.empty()) {
        int64_t dim = std::clamp<int64_t>(st.background_dim, 0, 85);
        double dim_alpha = static_cast<double>(dim) / 100.0;
        std::string css;
        if (show_image) {
            if (is_dark) {
                css = std::format(
                    ".{0} .sp-bg-scrim {{ background-color: rgba(6, 10, 18, {1:.2f}); }}\n",
                    self->cpp_data.instance_css_class,
                    std::clamp(dim_alpha, 0.14, 0.85)
                );
            } else {
                // In Light Mode, keep bright landscapes vivid with a very gentle luminous veil
                const double light_veil = std::clamp(dim_alpha * 0.65, 0.08, 0.55);
                css = std::format(
                    ".{0} .sp-bg-scrim {{ background-color: rgba(255, 255, 255, {1:.2f}); }}\n",
                    self->cpp_data.instance_css_class,
                    light_veil
                );
            }
        }
        gtk_css_provider_load_from_string(self->bg_css_provider, css.c_str());
    }
}

static void
apply_layout_and_visibility(SearchRecommendations* self)
{
    if (!self->cpp_data.settings_loaded) {
        return;
    }

    const auto& st = self->cpp_data.state;
    bool popover = self->compact_popover_mode;

    gtk_widget_set_visible(GTK_WIDGET(self->sp_sections_box), TRUE);
    gtk_widget_set_visible(GTK_WIDGET(self->clock_section), !popover && st.show_clock);
    gtk_widget_set_visible(GTK_WIDGET(self->search_section), !popover && st.show_search_bar);
    gtk_widget_set_visible(
        GTK_WIDGET(self->favorites_section),
        st.show_favorites && (!popover || self->cpp_data.has_favorites)
    );
    gtk_widget_set_visible(
        GTK_WIDGET(self->frequently_visited_section),
        st.show_frequently_visited && self->cpp_data.has_top_sites
    );
    gtk_widget_set_visible(GTK_WIDGET(self->top_sites_empty_label), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->reading_list_section), !popover && st.show_reading_list);
    gtk_widget_set_visible(GTK_WIDGET(self->privacy_section), !popover && st.show_privacy_summary);

    gtk_label_set_label(self->search_engine_badge, search_engine_display_name(st.search_engine));

    // Spacing
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-compact");
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-comfortable");
    bool compact = popover || st.spacing == orion::settings::StartPageSpacing::compact;
    gtk_widget_add_css_class(GTK_WIDGET(self), compact ? "sp-compact" : "sp-comfortable");

    // Tile size
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-tile-sm");
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-tile-md");
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-tile-lg");
    switch (st.tile_size) {
        case orion::settings::StartPageTileSize::small:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-tile-sm");
            break;
        case orion::settings::StartPageTileSize::large:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-tile-lg");
            break;
        case orion::settings::StartPageTileSize::medium:
        default:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-tile-md");
            break;
    }

    // Columns (keep min-children-per-line at 1 so sparse grids stay tightly centered)
    guint cols = static_cast<guint>(std::clamp<int64_t>(st.favorites_columns, 4, 8));
    if (popover) cols = std::min<guint>(cols, 4);
    gtk_flow_box_set_max_children_per_line(self->favorites_flowbox, cols);
    gtk_flow_box_set_min_children_per_line(self->favorites_flowbox, 1);
    gtk_flow_box_set_max_children_per_line(self->top_sites_flowbox, cols);
    gtk_flow_box_set_min_children_per_line(self->top_sites_flowbox, 1);

    // Alignment
    bool top_aligned = popover || st.vertical_alignment == orion::settings::StartPageAlignment::top;
    gtk_widget_set_valign(GTK_WIDGET(self->sp_outer_box), top_aligned ? GTK_ALIGN_START : GTK_ALIGN_CENTER);

    apply_background(self);
}

//------------------------------------------------------------------------------
// Add / Edit Favorite Dialog
//------------------------------------------------------------------------------

struct FavoriteDialogData {
    orion::ProfileId profile_id;
    orion::BookmarkFolderId folder_id;
    std::optional<orion::BookmarkId> edit_bookmark_id;
    AdwDialog* dialog;
    GtkEntry* title_entry;
    GtkEntry* url_entry;
    GtkLabel* error_label;
};

static void
on_favorite_dialog_save(GtkWidget* widget, gpointer user_data)
{
    (void)widget;
    auto* data = static_cast<FavoriteDialogData*>(user_data);

    std::string title = trim_whitespace(gtk_editable_get_text(GTK_EDITABLE(data->title_entry)));
    std::string raw_url = trim_whitespace(gtk_editable_get_text(GTK_EDITABLE(data->url_entry)));

    if (raw_url.empty()) {
        gtk_label_set_label(data->error_label, _("Please enter a website URL."));
        gtk_widget_set_visible(GTK_WIDGET(data->error_label), TRUE);
        return;
    }

    std::string normalized = orion::Uri::parse_user_input(raw_url.c_str()).uri();
    if (!orion::design::is_web_url(normalized)) {
        gtk_label_set_label(data->error_label, _("Please enter a valid http:// or https:// address."));
        gtk_widget_set_visible(GTK_WIDGET(data->error_label), TRUE);
        return;
    }

    if (title.empty()) {
        title = orion::design::short_site_name(orion::design::host_of(normalized));
    }

    if (data->edit_bookmark_id.has_value()) {
        orion::UpdateBookmarkQuery query{};
        query.id = *data->edit_bookmark_id;
        query.name = title;
        query.address = normalized;
        query.update_name = true;
        query.update_address = true;
        global_core_api->update_bookmark(query, [](orion::Error err) { VERIFY_LOG(err); });
    } else if (data->folder_id != orion::BookmarkFolderId(0)) {
        orion::CreateBookmarkQuery query{};
        query.profile_id = data->profile_id;
        query.name = title;
        query.address = normalized;
        query.parent_folder_id = data->folder_id;
        global_core_api->create_bookmark(query, [](orion::CreateBookmarkReply reply) { VERIFY_LOG(reply.err); });
    } else {
        orion::favorites::add(data->profile_id, title, normalized);
    }

    adw_dialog_close(data->dialog);
}

static void
present_favorite_editor_dialog(
    SearchRecommendations* self,
    std::optional<orion::BookmarkId> edit_id,
    const std::string& initial_title,
    const std::string& initial_url)
{
    AdwDialog* dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, edit_id.has_value() ? _("Edit Favorite") : _("Add Favorite"));
    adw_dialog_set_content_width(dialog, 380);

    GtkWidget* toolbar_view = adw_toolbar_view_new();
    GtkWidget* header = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(body, 20);
    gtk_widget_set_margin_end(body, 20);
    gtk_widget_set_margin_top(body, 14);
    gtk_widget_set_margin_bottom(body, 20);

    GtkWidget* title_label = gtk_label_new(_("Title"));
    gtk_widget_set_halign(title_label, GTK_ALIGN_START);
    gtk_widget_add_css_class(title_label, "caption");
    gtk_widget_add_css_class(title_label, "dim-label");

    GtkWidget* title_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(title_entry), _("e.g. GitHub"));
    gtk_editable_set_text(GTK_EDITABLE(title_entry), initial_title.c_str());

    GtkWidget* url_label = gtk_label_new(_("Address"));
    gtk_widget_set_halign(url_label, GTK_ALIGN_START);
    gtk_widget_add_css_class(url_label, "caption");
    gtk_widget_add_css_class(url_label, "dim-label");

    GtkWidget* url_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(url_entry), _("https://example.com"));
    gtk_editable_set_text(GTK_EDITABLE(url_entry), initial_url.c_str());

    GtkWidget* error_label = gtk_label_new("");
    gtk_widget_set_halign(error_label, GTK_ALIGN_START);
    gtk_widget_add_css_class(error_label, "error");
    gtk_widget_add_css_class(error_label, "caption");
    gtk_widget_set_visible(error_label, FALSE);

    GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    gtk_widget_set_margin_top(buttons, 6);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    GtkWidget* save_btn = cirrus_button_new(edit_id.has_value() ? _("Save") : _("Add Favorite"), CK_BUTTON_PRIMARY);
    gtk_widget_set_valign(cancel_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(save_btn, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(buttons), cancel_btn);
    gtk_box_append(GTK_BOX(buttons), save_btn);

    gtk_box_append(GTK_BOX(body), title_label);
    gtk_box_append(GTK_BOX(body), title_entry);
    gtk_box_append(GTK_BOX(body), url_label);
    gtk_box_append(GTK_BOX(body), url_entry);
    gtk_box_append(GTK_BOX(body), error_label);
    gtk_box_append(GTK_BOX(body), buttons);

    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), body);
    adw_dialog_set_child(dialog, toolbar_view);

    auto* data = new FavoriteDialogData{
        .profile_id = self->cpp_data.profile_id,
        .folder_id = self->cpp_data.favorites_folder_id,
        .edit_bookmark_id = edit_id,
        .dialog = dialog,
        .title_entry = GTK_ENTRY(title_entry),
        .url_entry = GTK_ENTRY(url_entry),
        .error_label = GTK_LABEL(error_label),
    };
    g_object_set_data_full(G_OBJECT(dialog), "fav-dialog-data", data,
        [](gpointer p) { delete static_cast<FavoriteDialogData*>(p); });

    g_signal_connect_swapped(cancel_btn, "clicked", G_CALLBACK(adw_dialog_close), dialog);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_favorite_dialog_save), data);
    g_signal_connect(url_entry, "activate", G_CALLBACK(on_favorite_dialog_save), data);
    g_signal_connect(title_entry, "activate", G_CALLBACK(on_favorite_dialog_save), data);
    g_signal_connect(url_entry, "changed", G_CALLBACK(+[](GtkEditable*, gpointer ud) {
        auto* d = static_cast<FavoriteDialogData*>(ud);
        if (gtk_widget_get_visible(GTK_WIDGET(d->error_label))) {
            gtk_widget_set_visible(GTK_WIDGET(d->error_label), FALSE);
        }
    }), data);

    adw_dialog_present(dialog, GTK_WIDGET(self));
    gtk_widget_grab_focus(initial_url.empty() ? url_entry : title_entry);
}

//------------------------------------------------------------------------------
// Tile Helpers (Favicon + Clean Letter Monogram + Context Menus)
//------------------------------------------------------------------------------

static GtkWidget*
build_site_icon_widget(SearchRecommendations* self, const std::string& title, const std::string& url, int pixel_size, GtkWidget* tile_box = nullptr)
{
    GtkWidget* stack = gtk_stack_new();
    gtk_widget_set_halign(stack, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(stack, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(stack, TRUE);
    gtk_widget_set_vexpand(stack, TRUE);

    std::string initial = orion::design::badge_initial(title, url);
    GtkWidget* monogram = gtk_label_new(initial.c_str());
    gtk_widget_add_css_class(monogram, "sp-monogram");
    {
        const int mono_px = monogram_pixel_size_for_icon(pixel_size);
        PangoAttrList* attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_size_new_absolute(mono_px * PANGO_SCALE));
        pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_SEMIBOLD));
        gtk_label_set_attributes(GTK_LABEL(monogram), attrs);
        pango_attr_list_unref(attrs);
    }
    gtk_stack_add_named(GTK_STACK(stack), monogram, "monogram");

    GtkWidget* img = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(img), pixel_size);
    gtk_widget_add_css_class(img, "sp-favicon");
    gtk_stack_add_named(GTK_STACK(stack), img, "icon");
    gtk_stack_set_visible_child_name(GTK_STACK(stack), "monogram");

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root) && orion::design::is_web_url(url)) {
        orion::gtk::WeakRefWrapper stack_weak(stack);
        orion::gtk::WeakRefWrapper img_weak(img);
        std::optional<orion::gtk::WeakRefWrapper> box_weak;
        if (tile_box) {
            box_weak.emplace(tile_box);
        }
        orion::gtk::load_favicon_for_url(ORION_WINDOW(root), url,
            [stack_weak, img_weak, box_weak](GIcon* icon) {
                if (!icon) return;
                auto s = stack_weak.lock();
                auto im = img_weak.lock();
                if (!s || !im) return;
                gtk_image_set_from_gicon(GTK_IMAGE(im.get()), icon);
                gtk_stack_set_visible_child_name(GTK_STACK(s.get()), "icon");
                if (box_weak) {
                    if (auto b = box_weak->lock()) {
                        gtk_widget_add_css_class(GTK_WIDGET(b.get()), "sp-tile-has-favicon");
                    }
                }
            }
        );
    }

    return stack;
}

static GtkWidget*
create_menu_row_button(const char* label, const char* icon_name, bool destructive = false)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "sp-menu-item");
    if (destructive) gtk_widget_add_css_class(btn, "destructive-action");

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    if (icon_name && *icon_name) {
        GtkWidget* ico = gtk_image_new_from_icon_name(icon_name);
        gtk_image_set_pixel_size(GTK_IMAGE(ico), 15);
        gtk_box_append(GTK_BOX(row), ico);
    }
    GtkWidget* lbl = gtk_label_new(label);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(row), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), row);
    return btn;
}

struct TileClickData {
    orion::gtk::WeakRefWrapper sr;
    std::string url;
    std::string title;
    orion::BookmarkId bookmark_id{0};
    orion::ReadingListEntryId reading_id{0};
    bool is_unread = false;
};

static void
on_tile_primary_clicked(GtkButton* btn, gpointer user_data)
{
    (void)btn;
    auto* data = static_cast<TileClickData*>(user_data);
    if (auto strong = data->sr.lock()) {
        open_url_in_window(SEARCH_RECOMMENDATIONS(strong.get()), data->url, false);
    }
}

static void
on_tile_middle_released(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    (void)gesture;
    (void)n_press;
    (void)x;
    (void)y;
    auto* data = static_cast<TileClickData*>(user_data);
    if (auto strong = data->sr.lock()) {
        open_url_in_window(SEARCH_RECOMMENDATIONS(strong.get()), data->url, true);
    }
}

static void
dismiss_context_popover(SearchRecommendations* self)
{
    if (!self || !self->active_context_popover) return;
    GtkPopover* pop = self->active_context_popover;
    self->active_context_popover = nullptr;
    if (gtk_widget_get_parent(GTK_WIDGET(pop)) != nullptr) {
        gtk_widget_unparent(GTK_WIDGET(pop));
    }
}

static GtkPopover*
create_context_popover(SearchRecommendations* self, GtkWidget* anchor, GtkWidget* content)
{
    dismiss_context_popover(self);

    GtkWidget* popover = gtk_popover_new();
    gtk_widget_set_parent(popover, GTK_WIDGET(self));
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), TRUE);
    gtk_popover_set_child(GTK_POPOVER(popover), content);

    graphene_point_t zero{};
    graphene_point_t pos{};
    if (gtk_widget_compute_point(anchor, GTK_WIDGET(self), &zero, &pos)) {
        GdkRectangle rect{
            .x = static_cast<int>(pos.x + gtk_widget_get_width(anchor) / 2),
            .y = static_cast<int>(pos.y + gtk_widget_get_height(anchor) / 2),
            .width = 1,
            .height = 1,
        };
        gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
    }

    self->active_context_popover = GTK_POPOVER(popover);

    orion::gtk::WeakRefWrapper sr_weak(self);
    auto* weak_box = new orion::gtk::WeakRefWrapper(std::move(sr_weak));
    g_signal_connect_data(
        popover,
        "closed",
        G_CALLBACK(+[](GtkPopover* pop, gpointer ud) {
            auto* w = static_cast<orion::gtk::WeakRefWrapper*>(ud);
            if (auto strong = w->lock()) {
                SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());
                if (sr->active_context_popover == pop) {
                    sr->active_context_popover = nullptr;
                }
            }
            if (gtk_widget_get_parent(GTK_WIDGET(pop)) != nullptr) {
                gtk_widget_unparent(GTK_WIDGET(pop));
            }
        }),
        weak_box,
        [](gpointer ud, GClosure*) { delete static_cast<orion::gtk::WeakRefWrapper*>(ud); },
        G_CONNECT_DEFAULT
    );

    return GTK_POPOVER(popover);
}

static void
show_favorite_context_popover(GtkWidget* anchor, TileClickData* data)
{
    auto strong = data->sr.lock();
    if (!strong) return;
    SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(box, 4);
    gtk_widget_set_margin_end(box, 4);
    gtk_widget_set_margin_top(box, 4);
    gtk_widget_set_margin_bottom(box, 4);

    GtkWidget* open_new_btn = create_menu_row_button(_("Open in New Tab"), "arrow1-top-right-symbolic");
    GtkWidget* edit_btn = create_menu_row_button(_("Edit Favorite…"), "document-edit-symbolic");
    GtkWidget* remove_btn = create_menu_row_button(_("Remove Favorite"), "cross-large-symbolic", true);

    gtk_box_append(GTK_BOX(box), open_new_btn);
    gtk_box_append(GTK_BOX(box), edit_btn);
    gtk_box_append(GTK_BOX(box), remove_btn);

    GtkPopover* popover = create_context_popover(sr, anchor, box);

    auto* menu_copy = new TileClickData(*data);
    g_object_set_data_full(G_OBJECT(popover), "tile-menu-data", menu_copy,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(open_new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                open_url_in_window(SEARCH_RECOMMENDATIONS(s.get()), d->url, true);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(edit_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                SearchRecommendations* rec = SEARCH_RECOMMENDATIONS(s.get());
                std::string t = d->title;
                std::string u = d->url;
                orion::BookmarkId bid = d->bookmark_id;
                gtk_popover_popdown(pop);
                present_favorite_editor_dialog(rec, bid, t, u);
                return;
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(remove_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d && d->bookmark_id != orion::BookmarkId(0)) {
            global_core_api->delete_bookmarks({d->bookmark_id}, [](orion::Error err) { VERIFY_LOG(err); });
        }
        gtk_popover_popdown(pop);
    }), popover);

    gtk_popover_popup(popover);
}

static void
show_top_site_context_popover(GtkWidget* anchor, TileClickData* data)
{
    auto strong = data->sr.lock();
    if (!strong) return;
    SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(box, 4);
    gtk_widget_set_margin_end(box, 4);
    gtk_widget_set_margin_top(box, 4);
    gtk_widget_set_margin_bottom(box, 4);

    GtkWidget* open_new_btn = create_menu_row_button(_("Open in New Tab"), "arrow1-top-right-symbolic");
    GtkWidget* add_fav_btn = create_menu_row_button(_("Add to Favorites"), "star-outline-thick-symbolic");

    gtk_box_append(GTK_BOX(box), open_new_btn);
    gtk_box_append(GTK_BOX(box), add_fav_btn);

    GtkPopover* popover = create_context_popover(sr, anchor, box);

    auto* menu_copy = new TileClickData(*data);
    g_object_set_data_full(G_OBJECT(popover), "tile-menu-data", menu_copy,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(open_new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                open_url_in_window(SEARCH_RECOMMENDATIONS(s.get()), d->url, true);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(add_fav_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                SearchRecommendations* rec = SEARCH_RECOMMENDATIONS(s.get());
                orion::favorites::add(rec->cpp_data.profile_id, d->title, d->url);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    gtk_popover_popup(popover);
}

static void
show_reading_item_context_popover(GtkWidget* anchor, TileClickData* data)
{
    auto strong = data->sr.lock();
    if (!strong) return;
    SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(box, 4);
    gtk_widget_set_margin_end(box, 4);
    gtk_widget_set_margin_top(box, 4);
    gtk_widget_set_margin_bottom(box, 4);

    GtkWidget* open_new_btn = create_menu_row_button(_("Open in New Tab"), "arrow1-top-right-symbolic");
    GtkWidget* toggle_read_btn = create_menu_row_button(
        data->is_unread ? _("Mark as Read") : _("Mark as Unread"),
        "check-plain-symbolic"
    );
    GtkWidget* remove_btn = create_menu_row_button(_("Remove from Reading List"), "cross-large-symbolic", true);

    gtk_box_append(GTK_BOX(box), open_new_btn);
    gtk_box_append(GTK_BOX(box), toggle_read_btn);
    gtk_box_append(GTK_BOX(box), remove_btn);

    GtkPopover* popover = create_context_popover(sr, anchor, box);

    auto* menu_copy = new TileClickData(*data);
    g_object_set_data_full(G_OBJECT(popover), "tile-menu-data", menu_copy,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(open_new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                open_url_in_window(SEARCH_RECOMMENDATIONS(s.get()), d->url, true);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(toggle_read_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d && d->reading_id != orion::ReadingListEntryId(0)) {
            orion::UpdateReadingListEntryQuery q{};
            q.id = d->reading_id;
            q.is_unread = !d->is_unread;
            q.update_is_unread = true;
            global_core_api->update_reading_list_entry(q, [](orion::Error err) { VERIFY_LOG(err); });
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(remove_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d && d->reading_id != orion::ReadingListEntryId(0)) {
            global_core_api->delete_reading_list_entries({d->reading_id}, [](orion::Error err) { VERIFY_LOG(err); });
        }
        gtk_popover_popdown(pop);
    }), popover);

    gtk_popover_popup(popover);
}

static GtkWidget*
build_site_tile(
    SearchRecommendations* self,
    const std::string& title,
    const std::string& url,
    orion::BookmarkId bookmark_id,
    bool is_favorite,
    const std::string& tooltip)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_focus_on_click(btn, FALSE);
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "sp-tile");
    gtk_widget_set_tooltip_text(btn, tooltip.empty() ? url.c_str() : tooltip.c_str());

    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(content, GTK_ALIGN_START);

    GtkWidget* icon_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(icon_box, GTK_ALIGN_CENTER);
    const int box_px = tile_box_size_for_tile(self->cpp_data.state.tile_size);
    gtk_widget_set_size_request(icon_box, box_px, box_px);
    gtk_widget_add_css_class(icon_box, "sp-tile-icon-box");

    int px = icon_pixel_size_for_tile(self->cpp_data.state.tile_size);
    GtkWidget* icon_stack = build_site_icon_widget(self, title, url, px, icon_box);
    gtk_box_append(GTK_BOX(icon_box), icon_stack);

    std::string display_title = title.empty()
        ? orion::design::short_site_name(orion::design::host_of(url))
        : title;
    GtkWidget* lbl = gtk_label_new(display_title.c_str());
    gtk_label_set_justify(GTK_LABEL(lbl), GTK_JUSTIFY_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(lbl), 11);
    gtk_label_set_lines(GTK_LABEL(lbl), 1);
    gtk_label_set_single_line_mode(GTK_LABEL(lbl), TRUE);
    gtk_widget_set_halign(lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(lbl, "sp-tile-label");

    gtk_box_append(GTK_BOX(content), icon_box);
    gtk_box_append(GTK_BOX(content), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), content);

    auto* data = new TileClickData{
        .sr = orion::gtk::WeakRefWrapper(self),
        .url = url,
        .title = display_title,
        .bookmark_id = bookmark_id,
    };
    g_object_set_data_full(G_OBJECT(btn), "sp-tile-data", data,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(btn, "clicked", G_CALLBACK(on_tile_primary_clicked), data);

    GtkGesture* middle = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), 2);
    g_signal_connect(middle, "released", G_CALLBACK(on_tile_middle_released), data);
    gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(middle));

    if (!self->compact_popover_mode) {
        GtkGesture* right = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), 3);
        if (is_favorite) {
            g_signal_connect(right, "released", G_CALLBACK(+[](GtkGestureClick* g, gint, gdouble, gdouble, gpointer ud) {
                GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                show_favorite_context_popover(w, static_cast<TileClickData*>(ud));
            }), data);
        } else {
            g_signal_connect(right, "released", G_CALLBACK(+[](GtkGestureClick* g, gint, gdouble, gdouble, gpointer ud) {
                GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                show_top_site_context_popover(w, static_cast<TileClickData*>(ud));
            }), data);
        }
        gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(right));
    }

    return btn;
}

static GtkWidget*
build_add_favorite_tile(SearchRecommendations* self)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_focus_on_click(btn, FALSE);
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "sp-tile");
    gtk_widget_add_css_class(btn, "sp-add-tile");
    gtk_widget_set_tooltip_text(btn, _("Add Favorite"));

    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(content, GTK_ALIGN_START);

    GtkWidget* icon_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(icon_box, GTK_ALIGN_CENTER);
    const int box_px = tile_box_size_for_tile(self->cpp_data.state.tile_size);
    gtk_widget_set_size_request(icon_box, box_px, box_px);
    gtk_widget_add_css_class(icon_box, "sp-tile-icon-box");
    gtk_widget_add_css_class(icon_box, "sp-add-tile-icon-box");

    GtkWidget* plus_img = gtk_image_new_from_icon_name("ph-plus-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(plus_img), 22);
    gtk_widget_set_halign(plus_img, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(plus_img, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(plus_img, TRUE);
    gtk_widget_set_vexpand(plus_img, TRUE);
    gtk_box_append(GTK_BOX(icon_box), plus_img);

    GtkWidget* lbl = gtk_label_new(_("Add"));
    gtk_label_set_justify(GTK_LABEL(lbl), GTK_JUSTIFY_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(lbl), 11);
    gtk_label_set_lines(GTK_LABEL(lbl), 1);
    gtk_label_set_single_line_mode(GTK_LABEL(lbl), TRUE);
    gtk_widget_set_halign(lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(lbl, "sp-tile-label");
    gtk_widget_add_css_class(lbl, "dim-label");

    gtk_box_append(GTK_BOX(content), icon_box);
    gtk_box_append(GTK_BOX(content), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), content);

    g_signal_connect_swapped(btn, "clicked", G_CALLBACK(+[](SearchRecommendations* sr) {
        present_favorite_editor_dialog(sr, std::nullopt, "", "");
    }), self);

    return btn;
}

//------------------------------------------------------------------------------
// Data Loaders (Favorites, Frequently Visited, Reading List, Privacy Report)
//------------------------------------------------------------------------------

static void
refresh_favorites(SearchRecommendations* self)
{
    if (self->cpp_data.profile_id == orion::ProfileId(0)) return;
    if (!self->cpp_data.state.show_favorites) return;
    uint64_t gen = ++self->cpp_data.favorites_gen;
    orion::gtk::WeakRefWrapper weak(self);

    orion::favorites::load(self->cpp_data.profile_id,
        [weak, gen](orion::BookmarkFolderId folder_id, std::vector<orion::BookmarkDto> bookmarks) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.favorites_gen != gen) return;

            s->cpp_data.favorites_folder_id = folder_id;
            clear_flowbox(s->favorites_flowbox);

            size_t shown = 0;
            for (const auto& bm : bookmarks) {
                if (!orion::design::is_web_url(bm.address)) continue;
                std::string tip = std::format("{}\n{}", bm.name, orion::design::display_url(bm.address));
                GtkWidget* tile = build_site_tile(s, bm.name, bm.address, bm.id, true, tip);
                gtk_flow_box_append(s->favorites_flowbox, tile);
                ++shown;
            }

            s->cpp_data.has_favorites = (shown > 0);
            if (!s->compact_popover_mode) {
                gtk_flow_box_append(s->favorites_flowbox, build_add_favorite_tile(s));
            }
            gtk_widget_set_visible(
                GTK_WIDGET(s->favorites_section),
                s->cpp_data.state.show_favorites && (!s->compact_popover_mode || shown > 0)
            );
        }
    );
}

static void
populate_top_sites_from_list(SearchRecommendations* self, const std::vector<CachedTopSite>& ranked)
{
    clear_flowbox(self->top_sites_flowbox);
    size_t max_sites = static_cast<size_t>(std::clamp<int64_t>(self->cpp_data.state.favorites_columns, 4, 8));
    if (self->compact_popover_mode) max_sites = std::min<size_t>(max_sites, 4);

    size_t shown = 0;
    for (const auto& item : ranked) {
        if (shown >= max_sites) break;
        std::string name = orion::design::short_site_name(item.host);
        std::string tip = std::format("{} · {} visits", item.host, item.count);
        GtkWidget* tile = build_site_tile(self, name, item.best_url, orion::BookmarkId(0), false, tip);
        gtk_flow_box_append(self->top_sites_flowbox, tile);
        ++shown;
    }

    self->cpp_data.has_top_sites = (shown > 0);
    gtk_widget_set_visible(GTK_WIDGET(self->top_sites_empty_label), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->top_sites_flowbox), shown > 0);
    gtk_widget_set_visible(
        GTK_WIDGET(self->frequently_visited_section),
        self->cpp_data.state.show_frequently_visited && shown > 0
    );
}

static void
refresh_top_sites(SearchRecommendations* self, bool force_refresh)
{
    if (self->cpp_data.profile_id == orion::ProfileId(0)) return;
    if (!self->cpp_data.state.show_frequently_visited) return;
    self->cpp_data.top_sites_dirty = false;

    const orion::ProfileId profile_id = self->cpp_data.profile_id;
    const int64_t now_us = g_get_monotonic_time();
    if (!force_refresh) {
        auto it = g_top_sites_cache.find(profile_id.value);
        if (it != g_top_sites_cache.end() &&
            it->second.valid &&
            (now_us - it->second.updated_monotonic_us) < kTopSitesCacheTtlUs) {
            populate_top_sites_from_list(self, it->second.items);
            return;
        }
    }

    uint64_t gen = ++self->cpp_data.top_sites_gen;
    orion::gtk::WeakRefWrapper weak(self);

    orion::ProfileHistoryQuery query{};
    query.profile_id = profile_id;
    query.limit = 400;

    global_core_api->get_history_entries(query,
        [weak, gen, profile_id](orion::GetHistoryEntriesReply reply) {
            VERIFY_LOG(reply.err);

            struct HostAgg {
                std::string host;
                std::string best_url;
                int64_t count = 0;
                int64_t latest_ts = 0;
            };

            std::map<std::string, HostAgg> by_host;
            for (const auto& entry : reply.entries) {
                if (!orion::design::is_web_url(entry.address)) continue;
                std::string host = orion::design::host_of(entry.address);
                if (host.empty()) continue;

                auto& agg = by_host[host];
                if (agg.host.empty()) {
                    agg.host = host;
                    agg.best_url = orion::design::site_root_of(entry.address);
                    if (agg.best_url.empty()) agg.best_url = entry.address;
                }
                agg.count++;
                if (entry.visited_at.value > agg.latest_ts) {
                    agg.latest_ts = entry.visited_at.value;
                }
            }

            std::vector<HostAgg> ranked;
            ranked.reserve(by_host.size());
            for (auto& [k, v] : by_host) {
                ranked.push_back(std::move(v));
            }
            std::sort(ranked.begin(), ranked.end(), [](const HostAgg& a, const HostAgg& b) {
                if (a.count != b.count) return a.count > b.count;
                return a.latest_ts > b.latest_ts;
            });

            constexpr size_t kMaxCachedTopSites = 16;
            std::vector<CachedTopSite> cached_items;
            cached_items.reserve(std::min(ranked.size(), kMaxCachedTopSites));
            for (const auto& item : ranked) {
                if (cached_items.size() >= kMaxCachedTopSites) break;
                cached_items.push_back(CachedTopSite{
                    .host = item.host,
                    .best_url = item.best_url,
                    .count = item.count,
                });
            }

            auto& cache_slot = g_top_sites_cache[profile_id.value];
            cache_slot.items = cached_items;
            cache_slot.updated_monotonic_us = g_get_monotonic_time();
            cache_slot.valid = true;

            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.top_sites_gen != gen) return;
            populate_top_sites_from_list(s, cache_slot.items);
        }
    );
}

static void
refresh_reading_list(SearchRecommendations* self)
{
    if (self->cpp_data.profile_id == orion::ProfileId(0)) return;
    if (self->compact_popover_mode || !self->cpp_data.state.show_reading_list) return;
    uint64_t gen = ++self->cpp_data.reading_list_gen;
    orion::gtk::WeakRefWrapper weak(self);

    orion::GetReadingListEntryIdsQuery query{};
    query.profile_id = self->cpp_data.profile_id;

    global_core_api->get_reading_list_entries_by_query(query,
        [weak, gen](orion::GetReadingListEntriesReply reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.reading_list_gen != gen) return;

            auto entries = std::move(reply.entries);
            std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                if (a.is_unread != b.is_unread) return a.is_unread > b.is_unread;
                return a.added_on.value > b.added_on.value;
            });

            clear_flowbox(s->reading_list_flowbox);
            size_t shown = 0;
            for (const auto& entry : entries) {
                if (shown >= 6) break;
                if (entry.address.empty()) continue;

                GtkWidget* btn = gtk_button_new();
                gtk_widget_set_focus_on_click(btn, FALSE);
                gtk_widget_add_css_class(btn, "flat");
                gtk_widget_add_css_class(btn, "sp-reading-card");
                gtk_widget_set_size_request(btn, 210, -1);
                gtk_widget_set_hexpand(btn, TRUE);

                GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
                gtk_widget_set_hexpand(row, TRUE);

                GtkWidget* icon_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
                gtk_widget_set_valign(icon_wrap, GTK_ALIGN_CENTER);
                gtk_widget_set_halign(icon_wrap, GTK_ALIGN_CENTER);
                gtk_widget_add_css_class(icon_wrap, "sp-reading-icon-box");
                GtkWidget* ico = build_site_icon_widget(s, entry.title, entry.address, 20);
                gtk_box_append(GTK_BOX(icon_wrap), ico);

                GtkWidget* text_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
                gtk_widget_set_hexpand(text_col, TRUE);
                gtk_widget_set_valign(text_col, GTK_ALIGN_CENTER);

                std::string host = orion::design::host_of(entry.address);
                std::string title = entry.title.empty() ? orion::design::short_site_name(host) : entry.title;
                std::string tip = std::format("{}\n{}", title, orion::design::display_url(entry.address));
                gtk_widget_set_tooltip_text(btn, tip.c_str());

                GtkWidget* title_lbl = gtk_label_new(title.c_str());
                gtk_widget_set_halign(title_lbl, GTK_ALIGN_START);
                gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(title_lbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(title_lbl), 1);
                gtk_widget_add_css_class(title_lbl, "sp-reading-title");

                GtkWidget* meta_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                if (entry.is_unread) {
                    GtkWidget* dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                    gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
                    gtk_widget_add_css_class(dot, "sp-unread-dot");
                    gtk_box_append(GTK_BOX(meta_row), dot);
                }
                GtkWidget* host_lbl = gtk_label_new(host.empty() ? entry.address.c_str() : host.c_str());
                gtk_widget_set_halign(host_lbl, GTK_ALIGN_START);
                gtk_label_set_xalign(GTK_LABEL(host_lbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(host_lbl), PANGO_ELLIPSIZE_END);
                gtk_widget_add_css_class(host_lbl, "sp-reading-host");
                gtk_box_append(GTK_BOX(meta_row), host_lbl);

                gtk_box_append(GTK_BOX(text_col), title_lbl);
                gtk_box_append(GTK_BOX(text_col), meta_row);

                gtk_box_append(GTK_BOX(row), icon_wrap);
                gtk_box_append(GTK_BOX(row), text_col);
                gtk_button_set_child(GTK_BUTTON(btn), row);

                auto* data = new TileClickData{
                    .sr = orion::gtk::WeakRefWrapper(s),
                    .url = entry.address,
                    .title = title,
                    .reading_id = entry.id,
                    .is_unread = entry.is_unread,
                };
                g_object_set_data_full(G_OBJECT(btn), "sp-reading-data", data,
                    [](gpointer p) { delete static_cast<TileClickData*>(p); });

                g_signal_connect(btn, "clicked", G_CALLBACK(on_tile_primary_clicked), data);

                GtkGesture* middle = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), 2);
                g_signal_connect(middle, "released", G_CALLBACK(on_tile_middle_released), data);
                gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(middle));

                GtkGesture* right = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), 3);
                g_signal_connect(right, "released", G_CALLBACK(+[](GtkGestureClick* g, gint, gdouble, gdouble, gpointer ud) {
                    GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                    show_reading_item_context_popover(w, static_cast<TileClickData*>(ud));
                }), data);
                gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(right));

                gtk_flow_box_append(s->reading_list_flowbox, btn);
                ++shown;
            }

            gtk_widget_set_visible(GTK_WIDGET(s->reading_list_empty_label), shown == 0);
            gtk_widget_set_visible(GTK_WIDGET(s->reading_list_flowbox), shown > 0);
        }
    );
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
struct PrivacyItpRequest {
    orion::gtk::WeakRefWrapper sr;
    uint64_t gen;
};

static void
on_itp_summary_loaded(GObject* source, GAsyncResult* result, gpointer user_data)
{
    std::unique_ptr<PrivacyItpRequest> req(static_cast<PrivacyItpRequest*>(user_data));

    GError* err = nullptr;
    GList* summary = webkit_network_session_get_itp_summary_finish(
        WEBKIT_NETWORK_SESSION(source), result, &err);
    defer([summary] {
        g_list_free_full(summary, reinterpret_cast<GDestroyNotify>(webkit_itp_third_party_unref));
    });

    auto strong = req->sr.lock();
    if (!strong) {
        if (err) g_error_free(err);
        return;
    }
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(strong.get());
    if (self->cpp_data.privacy_gen != req->gen) {
        if (err) g_error_free(err);
        return;
    }
    if (err) {
        g_error_free(err);
        return;
    }

    std::set<std::string> tracker_domains;
    std::set<std::string> protected_sites;
    std::vector<std::pair<std::string, size_t>> ranked_trackers;

    for (GList* item = summary; item != nullptr; item = item->next) {
        auto* tp = static_cast<WebKitITPThirdParty*>(item->data);
        const char* tp_dom = webkit_itp_third_party_get_domain(tp);
        if (!tp_dom || !*tp_dom) continue;

        size_t site_hits = 0;
        for (GList* fp_it = webkit_itp_third_party_get_first_parties(tp); fp_it != nullptr; fp_it = fp_it->next) {
            auto* fp = static_cast<WebKitITPFirstParty*>(fp_it->data);
            if (webkit_itp_first_party_get_website_data_access_allowed(fp)) continue;
            const char* fp_dom = webkit_itp_first_party_get_domain(fp);
            if (fp_dom && *fp_dom) {
                protected_sites.insert(fp_dom);
                ++site_hits;
            }
        }

        if (site_hits > 0 && tracker_domains.insert(tp_dom).second) {
            ranked_trackers.emplace_back(tp_dom, site_hits);
        }
    }

    std::sort(ranked_trackers.begin(), ranked_trackers.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });

    clear_box(self->privacy_chips_box);

    if (tracker_domains.empty()) {
        gtk_label_set_label(
            self->privacy_headline_label,
            self->cpp_data.state.tracking_prevention_enabled
                ? _("Tracking Prevention Active")
                : _("Tracking Prevention Paused")
        );
        gtk_label_set_label(
            self->privacy_subtitle_label,
            self->cpp_data.state.tracking_prevention_enabled
                ? _("No cross-site trackers encountered in this session yet.")
                : _("Enable Tracking Prevention in Settings to block cross-site trackers.")
        );
        gtk_widget_set_visible(GTK_WIDGET(self->privacy_chips_box), FALSE);
        return;
    }

    std::string headline = std::format(
        "{} {} prevented",
        tracker_domains.size(),
        tracker_domains.size() == 1 ? "tracker" : "trackers"
    );
    std::string subtitle = std::format(
        "Blocked from profiling you across {} {}.",
        protected_sites.size(),
        protected_sites.size() == 1 ? "website" : "websites"
    );
    gtk_label_set_label(self->privacy_headline_label, headline.c_str());
    gtk_label_set_label(self->privacy_subtitle_label, subtitle.c_str());

    size_t chip_count = 0;
    for (const auto& [dom, hits] : ranked_trackers) {
        if (chip_count >= 4) break;
        GtkWidget* chip = gtk_label_new(dom.c_str());
        gtk_widget_add_css_class(chip, "sp-tracker-chip");
        gtk_box_append(self->privacy_chips_box, chip);
        ++chip_count;
    }
    gtk_widget_set_visible(GTK_WIDGET(self->privacy_chips_box), chip_count > 0);
}
#endif

static void
refresh_privacy_report(SearchRecommendations* self)
{
    if (self->compact_popover_mode || !self->cpp_data.state.show_privacy_summary) return;
    uint64_t gen = ++self->cpp_data.privacy_gen;

    gtk_label_set_label(
        self->privacy_blocker_badge,
        self->cpp_data.state.content_blockers_enabled
            ? _("Content Blockers: On")
            : _("Content Blockers: Off")
    );
    if (self->cpp_data.state.content_blockers_enabled) {
        gtk_widget_remove_css_class(GTK_WIDGET(self->privacy_blocker_badge), "dim-label");
    } else {
        gtk_widget_add_css_class(GTK_WIDGET(self->privacy_blocker_badge), "dim-label");
    }

    gtk_label_set_label(
        self->privacy_itp_badge,
        self->cpp_data.state.tracking_prevention_enabled
            ? _("Tracker Shield: On")
            : _("Tracker Shield: Off")
    );
    if (self->cpp_data.state.tracking_prevention_enabled) {
        gtk_widget_remove_css_class(GTK_WIDGET(self->privacy_itp_badge), "dim-label");
    } else {
        gtk_widget_add_css_class(GTK_WIDGET(self->privacy_itp_badge), "dim-label");
        gtk_label_set_label(self->privacy_headline_label, _("Tracking Prevention Paused"));
        gtk_label_set_label(
            self->privacy_subtitle_label,
            _("Enable Tracking Prevention in Settings to block cross-site trackers.")
        );
        clear_box(self->privacy_chips_box);
        gtk_widget_set_visible(GTK_WIDGET(self->privacy_chips_box), FALSE);
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;

    auto& factory = orion_window_get_webview_factory(ORION_WINDOW(root));
    WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
    if (!session) return;

    auto* req = new PrivacyItpRequest{
        .sr = orion::gtk::WeakRefWrapper(self),
        .gen = gen,
    };
    webkit_network_session_get_itp_summary(session, nullptr, on_itp_summary_loaded, req);
#else
    (void)gen;
#endif
}

//------------------------------------------------------------------------------
// Settings & Live Observers
//------------------------------------------------------------------------------

static void
load_privacy_settings_and_refresh(SearchRecommendations* self)
{
    orion::ProfileId profile_id = self->cpp_data.profile_id;
    if (profile_id == orion::ProfileId(0)) return;
    if (self->compact_popover_mode || !self->cpp_data.state.show_privacy_summary) return;

    orion::gtk::WeakRefWrapper weak(self);

    global_core_api->get_setting(profile_id, orion::settings::websites::content_blockers_setting_for_all_websites,
        [weak](orion::GetSettingReply<orion::settings::ContentBlockersWebsiteSetting> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.content_blockers_enabled =
                (reply.value != orion::settings::ContentBlockersWebsiteSetting::off);
            refresh_privacy_report(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::websites::tracking_prevention_setting_for_all_websites,
        [weak](orion::GetSettingReply<orion::settings::TrackingPreventionWebsiteSetting> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.tracking_prevention_enabled =
                (reply.value != orion::settings::TrackingPreventionWebsiteSetting::off);
            refresh_privacy_report(s);
        }
    );
}

static void
load_all_settings(SearchRecommendations* self)
{
    orion::ProfileId profile_id = self->cpp_data.profile_id;
    if (profile_id == orion::ProfileId(0)) return;
    orion::gtk::WeakRefWrapper weak(self);

    // Coalesce all Start Page settings into a single prefix query (instead of 16 individual DB round-trips).
    const std::string sp_prefix = orion::settings::start_page::realm_name() + "::";
    global_core_api->get_settings_by_key_prefix(
        profile_id,
        sp_prefix,
        [weak](orion::GetSettingsByKeyPrefixReply reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());

            const bool was_loaded = s->cpp_data.settings_loaded;
            const StartPageState prev = s->cpp_data.state;
            StartPageState next{};
            next.search_engine = prev.search_engine;
            next.content_blockers_enabled = prev.content_blockers_enabled;
            next.tracking_prevention_enabled = prev.tracking_prevention_enabled;

            for (const auto& row : reply.settings) {
                apply_start_page_setting_kv(next, row.key, row.value);
            }

            s->cpp_data.state = std::move(next);
            s->cpp_data.settings_loaded = true;
            g_cached_start_page_state[s->cpp_data.profile_id.value] = s->cpp_data.state;
            apply_layout_and_visibility(s);

            const auto& cur = s->cpp_data.state;
            const bool tile_size_changed = (cur.tile_size != prev.tile_size);
            const bool cols_changed = (cur.favorites_columns != prev.favorites_columns);

            if ((cur.show_favorites && !was_loaded) ||
                (!prev.show_favorites && cur.show_favorites) ||
                (cur.show_favorites && tile_size_changed)) {
                refresh_favorites(s);
            }
            if ((cur.show_frequently_visited && !was_loaded) ||
                (!prev.show_frequently_visited && cur.show_frequently_visited) ||
                (cur.show_frequently_visited && (tile_size_changed || cols_changed))) {
                refresh_top_sites(s, false);
            }
            if (!s->compact_popover_mode &&
                ((cur.show_reading_list && !was_loaded) || (!prev.show_reading_list && cur.show_reading_list))) {
                refresh_reading_list(s);
            }
            if (!s->compact_popover_mode &&
                ((cur.show_privacy_summary && !was_loaded) || (!prev.show_privacy_summary && cur.show_privacy_summary))) {
                load_privacy_settings_and_refresh(s);
            }
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::search::search_engine,
        [weak](orion::GetSettingReply<orion::settings::SearchEngine> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.search_engine = reply.value;
            gtk_label_set_label(s->search_engine_badge, search_engine_display_name(reply.value));
        }
    );

    if (self->cpp_data.state.show_privacy_summary && !self->compact_popover_mode) {
        load_privacy_settings_and_refresh(self);
    }
}

static void
attach_observers(SearchRecommendations* self)
{
    if (self->observers_attached) return;
    self->observers_attached = TRUE;

    orion::gtk::WeakRefWrapper weak(self);

    self->cpp_data.settings_observer = global_core_api->settings_change().add_observer(
        [weak](const orion::SettingsChange& change) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());

            const StartPageState prev = s->cpp_data.state;
            bool bg_changed = false;
            bool layout_changed = false;
            bool privacy_changed = false;
            bool search_engine_changed = false;

            for (const auto& upd : change.updated) {
                if (upd.profile_id != s->cpp_data.profile_id) continue;
                if (upd.realm == "settings::start_page") {
                    apply_start_page_setting_kv(
                        s->cpp_data.state,
                        upd.key,
                        upd.new_value,
                        &bg_changed,
                        &layout_changed
                    );
                } else if (upd.key == orion::settings::search::search_engine.key()) {
                    auto eng = s->cpp_data.state.search_engine;
                    if (!orion::settings::unmarshal_value(upd.new_value, &eng)) {
                        s->cpp_data.state.search_engine = eng;
                        search_engine_changed = true;
                    }
                } else if (upd.key == orion::settings::websites::content_blockers_setting_for_all_websites.key()) {
                    auto cb_val = orion::settings::ContentBlockersWebsiteSetting::on;
                    if (!orion::settings::unmarshal_value(upd.new_value, &cb_val)) {
                        s->cpp_data.state.content_blockers_enabled =
                            (cb_val != orion::settings::ContentBlockersWebsiteSetting::off);
                        privacy_changed = true;
                    }
                } else if (upd.key == orion::settings::websites::tracking_prevention_setting_for_all_websites.key()) {
                    auto tp_val = orion::settings::TrackingPreventionWebsiteSetting::on;
                    if (!orion::settings::unmarshal_value(upd.new_value, &tp_val)) {
                        s->cpp_data.state.tracking_prevention_enabled =
                            (tp_val != orion::settings::TrackingPreventionWebsiteSetting::off);
                        privacy_changed = true;
                    }
                }
            }

            if (s->cpp_data.settings_loaded) {
                g_cached_start_page_state[s->cpp_data.profile_id.value] = s->cpp_data.state;
            }

            const auto& cur = s->cpp_data.state;
            const bool tile_size_changed = (cur.tile_size != prev.tile_size);
            const bool cols_changed = (cur.favorites_columns != prev.favorites_columns);
            const bool need_favs =
                (!prev.show_favorites && cur.show_favorites) || (cur.show_favorites && tile_size_changed);
            const bool need_top =
                (!prev.show_frequently_visited && cur.show_frequently_visited) ||
                (cur.show_frequently_visited && (tile_size_changed || cols_changed));
            const bool need_rl = (!prev.show_reading_list && cur.show_reading_list);
            const bool need_priv_load = (!prev.show_privacy_summary && cur.show_privacy_summary);
            const bool need_priv_refresh =
                (!need_priv_load && privacy_changed && cur.show_privacy_summary && !s->compact_popover_mode);

            if (!gtk_widget_get_mapped(GTK_WIDGET(s))) {
                if (layout_changed || search_engine_changed) {
                    s->cpp_data.layout_dirty = true;
                    s->cpp_data.needs_refresh = true;
                } else if (bg_changed) {
                    s->cpp_data.bg_dirty = true;
                    s->cpp_data.needs_refresh = true;
                }
                if (need_favs) {
                    s->cpp_data.favorites_dirty = true;
                    s->cpp_data.needs_refresh = true;
                }
                if (need_top) {
                    s->cpp_data.top_sites_dirty = true;
                    s->cpp_data.needs_refresh = true;
                }
                if (need_rl) {
                    s->cpp_data.reading_list_dirty = true;
                    s->cpp_data.needs_refresh = true;
                }
                if (need_priv_load || need_priv_refresh) {
                    s->cpp_data.privacy_dirty = true;
                    s->cpp_data.needs_refresh = true;
                }
                return;
            }

            if (search_engine_changed && !layout_changed) {
                gtk_label_set_label(s->search_engine_badge, search_engine_display_name(cur.search_engine));
            }
            if (layout_changed) {
                apply_layout_and_visibility(s);
            } else if (bg_changed) {
                apply_background(s);
            }

            if (need_favs) {
                refresh_favorites(s);
            }
            if (need_top) {
                refresh_top_sites(s, false);
            }
            if (need_rl) {
                refresh_reading_list(s);
            }
            if (need_priv_load) {
                load_privacy_settings_and_refresh(s);
            } else if (need_priv_refresh) {
                refresh_privacy_report(s);
            }
        }
    );

    self->cpp_data.bookmarks_observer = global_core_api->bookmarks_change().add_observer(
        [weak](const orion::BookmarksChange&) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (!s->cpp_data.state.show_favorites) return;
            if (gtk_widget_get_mapped(GTK_WIDGET(s))) {
                refresh_favorites(s);
            } else {
                s->cpp_data.favorites_dirty = true;
                s->cpp_data.needs_refresh = true;
            }
        }
    );

    self->cpp_data.history_observer = global_core_api->history_entries_change().add_observer(
        [weak](const orion::HistoryEntriesChange&) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            g_top_sites_cache.erase(s->cpp_data.profile_id.value);
            if (!s->cpp_data.state.show_frequently_visited) return;
            if (gtk_widget_get_mapped(GTK_WIDGET(s))) {
                refresh_top_sites(s, true);
            } else {
                s->cpp_data.top_sites_dirty = true;
                s->cpp_data.needs_refresh = true;
            }
        }
    );

    self->cpp_data.reading_list_observer = global_core_api->reading_list_entries_change().add_observer(
        [weak](const orion::ReadingListEntriesChange&) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->compact_popover_mode || !s->cpp_data.state.show_reading_list) return;
            if (gtk_widget_get_mapped(GTK_WIDGET(s))) {
                refresh_reading_list(s);
            } else {
                s->cpp_data.reading_list_dirty = true;
                s->cpp_data.needs_refresh = true;
            }
        }
    );
}

static void
detach_observers(SearchRecommendations* self)
{
    if (!self->observers_attached) return;
    self->observers_attached = FALSE;

    if (self->cpp_data.settings_observer.value) {
        global_core_api->settings_change().remove_observer(self->cpp_data.settings_observer);
        self->cpp_data.settings_observer = {};
    }
    if (self->cpp_data.bookmarks_observer.value) {
        global_core_api->bookmarks_change().remove_observer(self->cpp_data.bookmarks_observer);
        self->cpp_data.bookmarks_observer = {};
    }
    if (self->cpp_data.history_observer.value) {
        global_core_api->history_entries_change().remove_observer(self->cpp_data.history_observer);
        self->cpp_data.history_observer = {};
    }
    if (self->cpp_data.reading_list_observer.value) {
        global_core_api->reading_list_entries_change().remove_observer(self->cpp_data.reading_list_observer);
        self->cpp_data.reading_list_observer = {};
    }
}

//------------------------------------------------------------------------------
// Template Callbacks & Widget Lifecycle
//------------------------------------------------------------------------------

static void
on_quick_search_activate(GtkEntry* entry, gpointer user_data)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(user_data);
    std::string query = trim_whitespace(gtk_editable_get_text(GTK_EDITABLE(entry)));
    if (query.empty()) return;

    std::string target_uri;
    if (looks_like_direct_url(query)) {
        target_uri = orion::Uri::parse_user_input(query.c_str()).uri();
    } else {
        orion::SearchEngineInfo info{};
        if (!orion::get_search_engine_info(self->cpp_data.state.search_engine, &info)) {
            target_uri = orion::get_search_uri(info.search_uri_template, query).uri();
        } else {
            target_uri = orion::get_search_uri("https://kagi.com/search?q=%s", query).uri();
        }
    }

    gtk_editable_set_text(GTK_EDITABLE(entry), "");
    open_url_in_window(self, target_uri, false);
}

static void
on_start_page_capture_pressed(
    GtkGestureClick* /*gesture*/,
    gint /*n_press*/,
    gdouble x,
    gdouble y,
    gpointer user_data)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(user_data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !GTK_IS_WINDOW(root)) return;

    GtkWidget* focus_widget = gtk_window_get_focus(GTK_WINDOW(root));
    if (!focus_widget) return;

    const bool focus_is_editable =
        GTK_IS_EDITABLE(focus_widget) ||
        GTK_IS_TEXT(focus_widget) ||
        gtk_widget_get_ancestor(focus_widget, GTK_TYPE_ENTRY) != nullptr ||
        gtk_widget_get_ancestor(focus_widget, GTK_TYPE_SEARCH_ENTRY) != nullptr;
    if (!focus_is_editable) return;

    GtkWidget* picked = gtk_widget_pick(GTK_WIDGET(self), x, y, GTK_PICK_DEFAULT);
    if (picked) {
        if (picked == GTK_WIDGET(self->quick_search_entry) ||
            gtk_widget_is_ancestor(picked, GTK_WIDGET(self->quick_search_entry)) ||
            widget_is_in_css_class_ancestor(picked, "sp-search-bar") ||
            gtk_widget_get_ancestor(picked, GTK_TYPE_EDITABLE) != nullptr ||
            GTK_IS_BUTTON(picked) ||
            gtk_widget_get_ancestor(picked, GTK_TYPE_BUTTON) != nullptr) {
            return;
        }
    }

    gtk_window_set_focus(GTK_WINDOW(root), nullptr);
}

static void
on_show_preferences_popover_button_clicked(GtkButton* button, SearchRecommendations* sr)
{
    if (sr->show_preferences_popover == nullptr) {
        sr->show_preferences_popover = start_page_settings_popover_new();
        gtk_widget_set_parent(GTK_WIDGET(sr->show_preferences_popover), GTK_WIDGET(sr));
    }

    graphene_point_t zero{};
    graphene_point_t pos{};
    if (!gtk_widget_compute_point(GTK_WIDGET(button), GTK_WIDGET(sr), &zero, &pos)) {
        orion::log_warning("failed to compute position for start page settings popover");
    }

    GdkRectangle rect{
        .x = int(pos.x + gtk_widget_get_width(GTK_WIDGET(button)) / 2),
        .y = int(pos.y),
        .width = 1,
        .height = 1,
    };
    gtk_popover_set_pointing_to(sr->show_preferences_popover, &rect);
    gtk_popover_set_has_arrow(sr->show_preferences_popover, TRUE);
    orion::gtk::install_popover_window_clamp(sr->show_preferences_popover, 4, 10);
    orion::gtk::clamp_popover_to_window(sr->show_preferences_popover, GTK_WIDGET(sr), 4, 10);
    gtk_popover_popup(sr->show_preferences_popover);
}

void
search_recommendations_hide_overlay(SearchRecommendations* self)
{
    self->compact_popover_mode = TRUE;
    gtk_widget_set_visible(GTK_WIDGET(self->overlay_box), FALSE);
    apply_layout_and_visibility(self);
}

static void
search_recommendations_root(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(search_recommendations_parent_class)->root(widget);

    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(widget);
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!root || !ORION_IS_WINDOW(root)) {
        return;
    }

    OrionWindow* win = ORION_WINDOW(root);
    self->cpp_data.profile_id = orion_window_get_profile_id(win);
    orion::WindowId window_id = orion_window_get_window_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_windows({window_id}, [window_id, self_weak](orion::GetWindowsReply reply) {
        VERIFY_LOG(reply.err);
        if (reply.windows.empty()) return;
        auto strong = self_weak.lock();
        if (!strong) return;
        SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
        gtk_widget_set_visible(GTK_WIDGET(s->private_browsing_info_box), reply.windows.at(0).is_private);
    });

    attach_observers(self);

    // Avoid flashing the built-in default wallpaper/sections before the user's real Start Page
    // settings finish loading from SQLite. On subsequent tabs in the same session, seed immediately
    // from the per-profile cache for zero latency and zero flash.
    auto cached_it = g_cached_start_page_state.find(self->cpp_data.profile_id.value);
    if (cached_it != g_cached_start_page_state.end()) {
        self->cpp_data.state = cached_it->second;
        self->cpp_data.settings_loaded = true;
        apply_layout_and_visibility(self);
        if (self->cpp_data.state.show_favorites) {
            refresh_favorites(self);
        }
        if (self->cpp_data.state.show_frequently_visited) {
            refresh_top_sites(self);
        }
        if (!self->compact_popover_mode && self->cpp_data.state.show_reading_list) {
            refresh_reading_list(self);
        }
        if (!self->compact_popover_mode && self->cpp_data.state.show_privacy_summary) {
            refresh_privacy_report(self);
        }
    }
    load_all_settings(self);
}

static gboolean
search_recommendations_grab_focus(GtkWidget* widget)
{
    (void)widget;
    // Never steal keyboard focus from #address-entry when a new tab opens.
    return FALSE;
}

static gboolean
search_recommendations_focus(GtkWidget* widget, GtkDirectionType direction)
{
    // Refuse automatic focus traversal from outside (e.g. tab switch / initial map)
    // so #address-entry keeps focus. Allow internal navigation once explicitly clicked.
    if (gtk_widget_get_focus_child(widget) == nullptr) {
        return FALSE;
    }
    return GTK_WIDGET_CLASS(search_recommendations_parent_class)->focus(widget, direction);
}

static void
search_recommendations_dispose(GObject* gobject)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(gobject);

    detach_observers(self);

    if (self->clock_timer_id) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }

    if (self->bg_css_provider) {
        if (GdkDisplay* display = gdk_display_get_default()) {
            gtk_style_context_remove_provider_for_display(display, GTK_STYLE_PROVIDER(self->bg_css_provider));
        }
        g_clear_object(&self->bg_css_provider);
    }

    dismiss_context_popover(self);

    if (self->show_preferences_popover) {
        gtk_widget_unparent(GTK_WIDGET(self->show_preferences_popover));
        self->show_preferences_popover = nullptr;
    }

    gtk_widget_dispose_template(GTK_WIDGET(gobject), SEARCH_RECOMMENDATIONS_TYPE);
    G_OBJECT_CLASS(search_recommendations_parent_class)->dispose(gobject);
}

static void
search_recommendations_finalize(GObject* gobject)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(gobject);
    std::destroy_at(&self->cpp_data);
    G_OBJECT_CLASS(search_recommendations_parent_class)->finalize(gobject);
}

SearchRecommendations*
search_recommendations_new()
{
    return SEARCH_RECOMMENDATIONS(g_object_new(SEARCH_RECOMMENDATIONS_TYPE, NULL));
}

static void
search_recommendations_init(SearchRecommendations* self)
{
    std::construct_at(&self->cpp_data);
    self->show_preferences_popover = nullptr;
    self->active_context_popover = nullptr;
    self->bg_css_provider = nullptr;
    self->clock_timer_id = 0;
    self->compact_popover_mode = FALSE;
    self->observers_attached = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));
    gtk_widget_set_focusable(GTK_WIDGET(self), FALSE);

    // Keep wallpaper and sections hidden until real profile settings are seeded/loaded
    // so the default Start Page never flashes on startup.
    gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_picture), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_scrim), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->sp_sections_box), FALSE);

    uint64_t id = ++g_instance_counter;
    self->cpp_data.instance_css_class = std::format("sp-inst-{}", id);
    gtk_widget_add_css_class(GTK_WIDGET(self), self->cpp_data.instance_css_class.c_str());

    if (GdkDisplay* display = gdk_display_get_default()) {
        self->bg_css_provider = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(
            display,
            GTK_STYLE_PROVIDER(self->bg_css_provider),
            GTK_STYLE_PROVIDER_PRIORITY_USER + 2
        );
    }

    if (AdwStyleManager* sm = adw_style_manager_get_default()) {
        g_signal_connect_object(
            sm,
            "notify::dark",
            G_CALLBACK(+[](GObject*, GParamSpec*, gpointer user_data) {
                apply_background(SEARCH_RECOMMENDATIONS(user_data));
            }),
            self,
            G_CONNECT_DEFAULT
        );
    }

    // Click-outside-to-unfocus: clicking anywhere on the Start Page canvas outside
    // quick_search_entry and interactive tiles/buttons clears focus from any active
    // search/address input cleanly.
    GtkGesture* bg_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(bg_click), 1);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(bg_click), GTK_PHASE_CAPTURE);
    g_signal_connect(bg_click, "pressed", G_CALLBACK(on_start_page_capture_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(bg_click));

    ensure_memory_monitor_connected();
    update_clock_display(self);
}

static void
schedule_next_clock_tick(SearchRecommendations* self);

static gboolean
on_mapped_clock_tick(gpointer user_data)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(user_data);
    self->clock_timer_id = 0;
    if (!gtk_widget_get_mapped(GTK_WIDGET(self))) {
        return G_SOURCE_REMOVE;
    }
    update_clock_display(self);
    schedule_next_clock_tick(self);
    return G_SOURCE_REMOVE;
}

static void
schedule_next_clock_tick(SearchRecommendations* self)
{
    if (self->clock_timer_id != 0) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }
    if (!gtk_widget_get_mapped(GTK_WIDGET(self))) {
        return;
    }
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_r(&now, &tm_now);
    const guint secs_to_next_min = static_cast<guint>(std::clamp(60 - tm_now.tm_sec, 1, 60));
    self->clock_timer_id = g_timeout_add_seconds(secs_to_next_min, on_mapped_clock_tick, self);
}

static void
search_recommendations_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(search_recommendations_parent_class)->map(widget);
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(widget);
    update_clock_display(self);
    schedule_next_clock_tick(self);

    if (self->cpp_data.needs_refresh || self->cpp_data.top_sites_dirty) {
        const bool do_layout = self->cpp_data.layout_dirty;
        const bool do_bg = self->cpp_data.bg_dirty;
        const bool do_favs = self->cpp_data.favorites_dirty;
        const bool do_top = self->cpp_data.top_sites_dirty;
        const bool do_rl = self->cpp_data.reading_list_dirty;
        const bool do_priv = self->cpp_data.privacy_dirty;

        self->cpp_data.needs_refresh = false;
        self->cpp_data.layout_dirty = false;
        self->cpp_data.bg_dirty = false;
        self->cpp_data.favorites_dirty = false;
        self->cpp_data.top_sites_dirty = false;
        self->cpp_data.reading_list_dirty = false;
        self->cpp_data.privacy_dirty = false;

        if (do_layout) {
            apply_layout_and_visibility(self);
        } else if (do_bg) {
            apply_background(self);
        }
        if (do_favs && self->cpp_data.state.show_favorites) {
            refresh_favorites(self);
        }
        if (do_top && self->cpp_data.state.show_frequently_visited) {
            refresh_top_sites(self, false);
        }
        if (do_rl && !self->compact_popover_mode && self->cpp_data.state.show_reading_list) {
            refresh_reading_list(self);
        }
        if (do_priv && !self->compact_popover_mode && self->cpp_data.state.show_privacy_summary) {
            load_privacy_settings_and_refresh(self);
        }
    }
}

static void
search_recommendations_unmap(GtkWidget* widget)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(widget);
    if (self->clock_timer_id != 0) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }
    GTK_WIDGET_CLASS(search_recommendations_parent_class)->unmap(widget);
}

static void
search_recommendations_class_init(SearchRecommendationsClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);

    G_OBJECT_CLASS(klass)->dispose = search_recommendations_dispose;
    G_OBJECT_CLASS(klass)->finalize = search_recommendations_finalize;
    widget_class->root = search_recommendations_root;
    widget_class->map = search_recommendations_map;
    widget_class->unmap = search_recommendations_unmap;
    widget_class->grab_focus = search_recommendations_grab_focus;
    widget_class->focus = search_recommendations_focus;

    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/search_recommendations.ui");

    gtk_widget_class_bind_template_callback(widget_class, on_show_preferences_popover_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_quick_search_activate);

    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_bg_picture);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_bg_scrim);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_outer_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_sections_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, private_browsing_info_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, clock_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, clock_time_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, clock_greeting_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, search_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, quick_search_entry);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, search_engine_badge);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, favorites_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, favorites_flowbox);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, frequently_visited_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, top_sites_flowbox);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, top_sites_empty_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, reading_list_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, reading_list_flowbox);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, reading_list_empty_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_headline_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_subtitle_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_chips_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_blocker_badge);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_itp_badge);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, overlay_box);

    signals[LINK_CLICKED_SIGNAL] = g_signal_new(
        "link-clicked",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_FIRST,
        0,
        nullptr,
        nullptr,
        nullptr,
        G_TYPE_NONE,
        0
    );
}
