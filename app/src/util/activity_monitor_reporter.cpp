#include "util/activity_monitor_reporter.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace cirrus::activity_monitor {

namespace {

constexpr const char* kProcessMapMessageName = "cirrus-web-process-map";
constexpr const char* kExtensionLibFilename = "libcirrus_proc_reporter.so";
constexpr const char* kEmDashLabelSuffix = " \xe2\x80\x94 Cirrus Web Content";
constexpr const char* kGenericLabel = "Cirrus Web Content";
constexpr const char* kPrivateLabel = "Private Browsing \xe2\x80\x94 Cirrus";
constexpr unsigned int kDebounceMs = 250;
constexpr size_t kMaxCachedPageMappings = 1024;

bool
ascii_iequals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<unsigned char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<unsigned char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

std::string
trim_ascii(std::string_view s)
{
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

bool
ensure_private_dir(const std::string& path) noexcept
{
    if (mkdir(path.c_str(), 0700) == 0) {
        return true;
    }
    if (errno != EEXIST) {
        return false;
    }
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) {
        return false;
    }
    return S_ISDIR(st.st_mode);
}

bool
write_all_fd(int fd, const char* data, size_t len) noexcept
{
    size_t written = 0;
    while (written < len) {
        const ssize_t n = write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool
directory_has_extension_so(const std::filesystem::path& dir) noexcept
{
    std::error_code ec;
    const auto candidate = dir / kExtensionLibFilename;
    return std::filesystem::is_regular_file(candidate, ec) && !ec;
}

} // namespace

uint64_t
parse_webkit_process_id_from_cmdline(std::string_view cmdline_nul_separated) noexcept
{
    const size_t first_nul = cmdline_nul_separated.find('\0');
    if (first_nul == std::string_view::npos || first_nul + 1 >= cmdline_nul_separated.size()) {
        return 0;
    }
    const size_t second_nul = cmdline_nul_separated.find('\0', first_nul + 1);
    const std::string_view arg1 = (second_nul == std::string_view::npos)
        ? cmdline_nul_separated.substr(first_nul + 1)
        : cmdline_nul_separated.substr(first_nul + 1, second_nul - (first_nul + 1));

    if (arg1.empty()) {
        return 0;
    }

    uint64_t value = 0;
    for (char ch : arg1) {
        if (ch < '0' || ch > '9') {
            return 0;
        }
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (value > (UINT64_MAX - digit) / 10ULL) {
            return 0;
        }
        value = value * 10ULL + digit;
    }
    return value;
}

std::string
extract_http_host(std::string_view uri)
{
    const size_t scheme_end = uri.find("://");
    if (scheme_end == std::string_view::npos) {
        return {};
    }
    const std::string_view scheme = uri.substr(0, scheme_end);
    if (!ascii_iequals(scheme, "http") && !ascii_iequals(scheme, "https")) {
        return {};
    }

    std::string_view rest = uri.substr(scheme_end + 3);
    const size_t auth_end = rest.find_first_of("/?#");
    std::string_view authority = (auth_end == std::string_view::npos)
        ? rest
        : rest.substr(0, auth_end);

    if (authority.empty()) {
        return {};
    }

    // Strip optional userinfo@.
    const size_t at_pos = authority.rfind('@');
    if (at_pos != std::string_view::npos) {
        authority = authority.substr(at_pos + 1);
    }
    if (authority.empty()) {
        return {};
    }

    std::string_view host_view;
    if (authority.front() == '[') {
        const size_t close_bracket = authority.find(']');
        if (close_bracket == std::string_view::npos || close_bracket <= 1) {
            return {};
        }
        host_view = authority.substr(0, close_bracket + 1);
    } else {
        const size_t colon = authority.find(':');
        host_view = (colon == std::string_view::npos) ? authority : authority.substr(0, colon);
    }

    if (host_view.empty()) {
        return {};
    }

    std::string host;
    host.reserve(host_view.size());
    for (char ch : host_view) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u <= 0x20 || u == 0x7f) {
            return {};
        }
        if (u >= 'A' && u <= 'Z') {
            host.push_back(static_cast<char>(u - 'A' + 'a'));
        } else {
            host.push_back(ch);
        }
    }
    return host;
}

std::string
json_escape(std::string_view input)
{
    std::string out;
    out.reserve(input.size() + 8);
    for (char ch : input) {
        const unsigned char u = static_cast<unsigned char>(ch);
        switch (u) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (u < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(u));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string
build_report_json(uint64_t owner_pid, const std::vector<TabSnapshot>& tabs)
{
    std::map<uint64_t, std::vector<const TabSnapshot*>> grouped;
    for (const auto& tab : tabs) {
        if (tab.webkit_process_id == 0) {
            continue;
        }
        grouped[tab.webkit_process_id].push_back(&tab);
    }

    std::string out;
    out.reserve(256 + grouped.size() * 256);

    char num_buf[32];
    std::snprintf(num_buf, sizeof(num_buf), "%llu", static_cast<unsigned long long>(owner_pid));

    out += "{\"owner_pid\":";
    out += num_buf;
    out += ",\"app\":\"Cirrus\",\"processes\":[";

    bool first_proc = true;
    for (const auto& [proc_id, proc_tabs] : grouped) {
        if (proc_tabs.empty()) {
            continue;
        }
        if (!first_proc) {
            out += ',';
        }
        first_proc = false;

        bool any_audible = false;
        bool any_private = false;
        for (const TabSnapshot* t : proc_tabs) {
            if (t->is_playing_audio) {
                any_audible = true;
            }
            if (t->is_private) {
                any_private = true;
            }
        }

        std::snprintf(num_buf, sizeof(num_buf), "%llu", static_cast<unsigned long long>(proc_id));
        out += "{\"webkit_process_id\":";
        out += num_buf;

        if (any_private) {
            // Privacy invariant: omit title, url, detail, and extra when any tab in this
            // WebKitWebProcess belongs to an ephemeral/private browsing session.
            out += ",\"label\":\"";
            out += json_escape(kPrivateLabel);
            out += "\"";
        } else {
            const TabSnapshot* best = proc_tabs.front();
            auto rank = [](const TabSnapshot* t) {
                const bool has_host = !extract_http_host(t->uri).empty();
                return std::tuple<bool, bool, uint64_t>(t->is_mapped, has_host, t->active_seq);
            };
            auto best_rank = rank(best);
            for (size_t i = 1; i < proc_tabs.size(); ++i) {
                const auto r = rank(proc_tabs[i]);
                if (r > best_rank) {
                    best = proc_tabs[i];
                    best_rank = r;
                }
            }

            const std::string host = extract_http_host(best->uri);
            const std::string title = trim_ascii(best->title);
            const std::string url = trim_ascii(best->uri);
            const std::string label = host.empty()
                ? std::string(kGenericLabel)
                : (host + kEmDashLabelSuffix);
            const std::string detail = !title.empty()
                ? title
                : (!host.empty() ? host : url);

            out += ",\"label\":\"";
            out += json_escape(label);
            out += "\"";

            if (!title.empty()) {
                out += ",\"title\":\"";
                out += json_escape(title);
                out += "\"";
            }
            if (!url.empty()) {
                out += ",\"url\":\"";
                out += json_escape(url);
                out += "\"";
            }
            if (!detail.empty()) {
                out += ",\"detail\":\"";
                out += json_escape(detail);
                out += "\"";
            }
            if (!host.empty()) {
                out += ",\"extra\":{\"Host\":\"";
                out += json_escape(host);
                out += "\"}";
            }
        }

        std::snprintf(num_buf, sizeof(num_buf), "%zu", proc_tabs.size());
        out += ",\"tabs\":";
        out += num_buf;
        out += ",\"audible\":";
        out += any_audible ? "true" : "false";
        out += ",\"private\":";
        out += any_private ? "true" : "false";
        out += '}';
    }

    out += "]}\n";
    return out;
}

std::string
report_file_path(std::string_view runtime_dir, uint64_t owner_pid)
{
    if (runtime_dir.empty() || owner_pid == 0) {
        return {};
    }
    std::string base(runtime_dir);
    while (base.size() > 1 && base.back() == '/') {
        base.pop_back();
    }
    char name_buf[64];
    std::snprintf(
        name_buf,
        sizeof(name_buf),
        "/activity-monitor/processes/cirrus-%llu.json",
        static_cast<unsigned long long>(owner_pid));
    base += name_buf;
    return base;
}

bool
write_report_atomically(
    std::string_view runtime_dir,
    uint64_t owner_pid,
    std::string_view json_payload) noexcept
{
    if (runtime_dir.empty() || owner_pid == 0) {
        return false;
    }

    std::string base(runtime_dir);
    while (base.size() > 1 && base.back() == '/') {
        base.pop_back();
    }

    const std::string am_dir = base + "/activity-monitor";
    const std::string proc_dir = am_dir + "/processes";
    if (!ensure_private_dir(am_dir) || !ensure_private_dir(proc_dir)) {
        return false;
    }

    const std::string final_path = report_file_path(base, owner_pid);
    std::string tmp_template = proc_dir + "/.cirrus-" + std::to_string(owner_pid) + ".json.XXXXXX";
    std::vector<char> tmpl_buf(tmp_template.begin(), tmp_template.end());
    tmpl_buf.push_back('\0');

    const int fd = mkostemp(tmpl_buf.data(), O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    const std::string tmp_path(tmpl_buf.data());
    const bool ok_mode = (fchmod(fd, 0600) == 0);
    const bool ok_write = ok_mode && write_all_fd(fd, json_payload.data(), json_payload.size());
    const bool ok_close = (close(fd) == 0);

    if (!ok_write || !ok_close) {
        unlink(tmp_path.c_str());
        return false;
    }

    if (rename(tmp_path.c_str(), final_path.c_str()) != 0) {
        unlink(tmp_path.c_str());
        return false;
    }
    return true;
}

void
remove_report_file(std::string_view runtime_dir, uint64_t owner_pid) noexcept
{
    const std::string path = report_file_path(runtime_dir, owner_pid);
    if (!path.empty()) {
        unlink(path.c_str());
    }
}

std::string
find_web_extensions_dir()
{
    if (const char* env_dir = std::getenv("CIRRUS_WEB_EXTENSIONS_DIR"); env_dir && env_dir[0] != '\0') {
        const std::filesystem::path p(env_dir);
        if (directory_has_extension_so(p)) {
            return p.string();
        }
    }

    char exe_buf[4096];
    const ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len > 0) {
        exe_buf[len] = '\0';
        std::error_code ec;
        const std::filesystem::path exe_dir = std::filesystem::path(exe_buf).parent_path();
        const std::filesystem::path candidates[] = {
            exe_dir / "web-extensions",
            exe_dir / ".." / "lib" / "cirrus" / "web-extensions",
            exe_dir / ".." / "lib64" / "cirrus" / "web-extensions",
        };
        for (const auto& candidate : candidates) {
            if (directory_has_extension_so(candidate)) {
                const auto canonical = std::filesystem::weakly_canonical(candidate, ec);
                return ec ? candidate.string() : canonical.string();
            }
        }
    }

    return {};
}

#if !defined(CIRRUS_ACTIVITY_MONITOR_UNIT_TEST)

namespace {

struct TrackedView {
    uint64_t active_seq = 0;
    uint64_t last_page_id = 0;
    gulong sig_uri = 0;
    gulong sig_title = 0;
    gulong sig_audio = 0;
    gulong sig_load = 0;
    gulong sig_terminated = 0;
    gulong sig_map = 0;
};

struct TrackedContext {
    gulong sig_init_ext = 0;
    gulong sig_user_msg = 0;
};

struct ReporterState {
    bool shutting_down = false;
    uint64_t next_active_seq = 1;
    guint debounce_source_id = 0;
    std::string web_extensions_dir;
    bool web_extensions_dir_resolved = false;
    std::string last_written_json;
    std::unordered_map<uint64_t, uint64_t> page_to_proc;
    std::unordered_map<WebKitWebView*, TrackedView> views;
    std::unordered_map<WebKitWebContext*, TrackedContext> contexts;
};

ReporterState&
state()
{
    static ReporterState s;
    return s;
}

const std::string&
cached_web_extensions_dir()
{
    auto& st = state();
    if (!st.web_extensions_dir_resolved) {
        st.web_extensions_dir = find_web_extensions_dir();
        st.web_extensions_dir_resolved = true;
    }
    return st.web_extensions_dir;
}

void
prune_stale_page_mappings(ReporterState& st)
{
    if (st.page_to_proc.size() <= kMaxCachedPageMappings) {
        return;
    }
    std::unordered_set<uint64_t> live_pages;
    live_pages.reserve(st.views.size());
    for (const auto& [wv, _] : st.views) {
        const uint64_t pid = webkit_web_view_get_page_id(wv);
        if (pid > 0) {
            live_pages.insert(pid);
        }
    }
    for (auto it = st.page_to_proc.begin(); it != st.page_to_proc.end(); ) {
        if (live_pages.find(it->first) == live_pages.end()) {
            it = st.page_to_proc.erase(it);
        } else {
            ++it;
        }
    }
}

void
flush_report_now()
{
    auto& st = state();
    if (st.shutting_down) {
        return;
    }

    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir || runtime_dir[0] == '\0') {
        return;
    }

    std::vector<TabSnapshot> snapshots;
    snapshots.reserve(st.views.size());

    for (auto& [wv, meta] : st.views) {
        const uint64_t page_id = webkit_web_view_get_page_id(wv);
        meta.last_page_id = page_id;
        if (page_id == 0) {
            continue;
        }
        const auto it = st.page_to_proc.find(page_id);
        if (it == st.page_to_proc.end() || it->second == 0) {
            continue;
        }

        TabSnapshot snap{};
        snap.webkit_process_id = it->second;
        if (const char* uri = webkit_web_view_get_uri(wv); uri && uri[0] != '\0') {
            snap.uri = uri;
        }
        if (const char* title = webkit_web_view_get_title(wv); title && title[0] != '\0') {
            snap.title = title;
        }
        snap.is_playing_audio = webkit_web_view_is_playing_audio(wv) != FALSE;
        WebKitNetworkSession* session = webkit_web_view_get_network_session(wv);
        snap.is_private = (session != nullptr) && (webkit_network_session_is_ephemeral(session) != FALSE);
        snap.is_mapped = gtk_widget_get_mapped(GTK_WIDGET(wv)) != FALSE;
        snap.active_seq = meta.active_seq;
        snapshots.push_back(std::move(snap));
    }

    const uint64_t owner_pid = static_cast<uint64_t>(getpid());
    std::string payload = build_report_json(owner_pid, snapshots);
    if (payload == st.last_written_json) {
        return;
    }
    if (write_report_atomically(runtime_dir, owner_pid, payload)) {
        st.last_written_json = std::move(payload);
    }
}

gboolean
on_flush_timeout(gpointer /*user_data*/)
{
    auto& st = state();
    st.debounce_source_id = 0;
    flush_report_now();
    return G_SOURCE_REMOVE;
}

void
schedule_flush()
{
    auto& st = state();
    if (st.shutting_down) {
        return;
    }
    if (st.debounce_source_id == 0) {
        st.debounce_source_id = g_timeout_add(kDebounceMs, on_flush_timeout, nullptr);
    }
}

void
on_initialize_web_process_extensions(WebKitWebContext* context, gpointer /*user_data*/)
{
    const std::string& ext_dir = cached_web_extensions_dir();
    if (!ext_dir.empty() && context) {
        webkit_web_context_set_web_process_extensions_directory(context, ext_dir.c_str());
    }
}

gboolean
on_user_message_received(
    WebKitWebContext* /*context*/,
    WebKitUserMessage* message,
    gpointer /*user_data*/)
{
    if (!message) {
        return FALSE;
    }
    const char* name = webkit_user_message_get_name(message);
    if (!name || std::strcmp(name, kProcessMapMessageName) != 0) {
        return FALSE;
    }

    GVariant* params = webkit_user_message_get_parameters(message);
    if (params && g_variant_is_of_type(params, G_VARIANT_TYPE("(tt)"))) {
        guint64 proc_id = 0;
        guint64 page_id = 0;
        g_variant_get(params, "(tt)", &proc_id, &page_id);
        if (proc_id > 0 && page_id > 0) {
            auto& st = state();
            st.page_to_proc[static_cast<uint64_t>(page_id)] = static_cast<uint64_t>(proc_id);
            prune_stale_page_mappings(st);
            schedule_flush();
        }
    }
    return TRUE;
}

void
on_context_finalized(gpointer /*user_data*/, GObject* where_the_object_was)
{
    auto& st = state();
    st.contexts.erase(reinterpret_cast<WebKitWebContext*>(where_the_object_was));
}

void
bump_view_activity(WebKitWebView* wv)
{
    auto& st = state();
    auto it = st.views.find(wv);
    if (it != st.views.end()) {
        it->second.active_seq = st.next_active_seq++;
    }
}

void
on_view_uri_or_title_notify(GObject* obj, GParamSpec* /*pspec*/, gpointer /*user_data*/)
{
    bump_view_activity(WEBKIT_WEB_VIEW(obj));
    schedule_flush();
}

void
on_view_audio_notify(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer /*user_data*/)
{
    schedule_flush();
}

void
on_view_load_changed(WebKitWebView* wv, WebKitLoadEvent load_event, gpointer /*user_data*/)
{
    if (load_event == WEBKIT_LOAD_COMMITTED || load_event == WEBKIT_LOAD_FINISHED) {
        bump_view_activity(wv);
        schedule_flush();
    }
}

void
on_view_process_terminated(
    WebKitWebView* wv,
    WebKitWebProcessTerminationReason /*reason*/,
    gpointer /*user_data*/)
{
    auto& st = state();
    auto it = st.views.find(wv);
    if (it != st.views.end() && it->second.last_page_id > 0) {
        st.page_to_proc.erase(it->second.last_page_id);
        it->second.last_page_id = 0;
    }
    schedule_flush();
}

void
on_view_mapped(GtkWidget* widget, gpointer /*user_data*/)
{
    bump_view_activity(WEBKIT_WEB_VIEW(widget));
    schedule_flush();
}

void
on_view_finalized(gpointer /*user_data*/, GObject* where_the_object_was)
{
    auto& st = state();
    auto it = st.views.find(reinterpret_cast<WebKitWebView*>(where_the_object_was));
    if (it != st.views.end()) {
        if (it->second.last_page_id > 0) {
            st.page_to_proc.erase(it->second.last_page_id);
        }
        st.views.erase(it);
        schedule_flush();
    }
}

} // namespace

void
attach_web_context(WebKitWebContext* context)
{
    auto& st = state();
    if (!context || st.shutting_down) {
        return;
    }
    if (st.contexts.find(context) != st.contexts.end()) {
        return;
    }

    const std::string& ext_dir = cached_web_extensions_dir();
    if (!ext_dir.empty()) {
        webkit_web_context_add_path_to_sandbox(context, ext_dir.c_str(), TRUE);
        webkit_web_context_set_web_process_extensions_directory(context, ext_dir.c_str());
    }

    TrackedContext tc{};
    tc.sig_init_ext = g_signal_connect(
        context,
        "initialize-web-process-extensions",
        G_CALLBACK(on_initialize_web_process_extensions),
        nullptr);
    tc.sig_user_msg = g_signal_connect(
        context,
        "user-message-received",
        G_CALLBACK(on_user_message_received),
        nullptr);

    st.contexts.emplace(context, tc);
    g_object_weak_ref(G_OBJECT(context), on_context_finalized, nullptr);
}

void
track_web_view(WebKitWebView* web_view)
{
    auto& st = state();
    if (!web_view || st.shutting_down) {
        return;
    }
    if (st.views.find(web_view) != st.views.end()) {
        return;
    }

    if (WebKitWebContext* ctx = webkit_web_view_get_context(web_view)) {
        attach_web_context(ctx);
    }

    TrackedView tv{};
    tv.active_seq = st.next_active_seq++;
    tv.last_page_id = webkit_web_view_get_page_id(web_view);
    tv.sig_uri = g_signal_connect(
        web_view, "notify::uri", G_CALLBACK(on_view_uri_or_title_notify), nullptr);
    tv.sig_title = g_signal_connect(
        web_view, "notify::title", G_CALLBACK(on_view_uri_or_title_notify), nullptr);
    tv.sig_audio = g_signal_connect(
        web_view, "notify::is-playing-audio", G_CALLBACK(on_view_audio_notify), nullptr);
    tv.sig_load = g_signal_connect(
        web_view, "load-changed", G_CALLBACK(on_view_load_changed), nullptr);
    tv.sig_terminated = g_signal_connect(
        web_view, "web-process-terminated", G_CALLBACK(on_view_process_terminated), nullptr);
    tv.sig_map = g_signal_connect(
        web_view, "map", G_CALLBACK(on_view_mapped), nullptr);

    st.views.emplace(web_view, tv);
    g_object_weak_ref(G_OBJECT(web_view), on_view_finalized, nullptr);
    schedule_flush();
}

void
shutdown()
{
    auto& st = state();
    st.shutting_down = true;
    if (st.debounce_source_id != 0) {
        g_source_remove(st.debounce_source_id);
        st.debounce_source_id = 0;
    }

    for (const auto& [wv, tv] : st.views) {
        if (tv.sig_uri) g_signal_handler_disconnect(wv, tv.sig_uri);
        if (tv.sig_title) g_signal_handler_disconnect(wv, tv.sig_title);
        if (tv.sig_audio) g_signal_handler_disconnect(wv, tv.sig_audio);
        if (tv.sig_load) g_signal_handler_disconnect(wv, tv.sig_load);
        if (tv.sig_terminated) g_signal_handler_disconnect(wv, tv.sig_terminated);
        if (tv.sig_map) g_signal_handler_disconnect(wv, tv.sig_map);
        g_object_weak_unref(G_OBJECT(wv), on_view_finalized, nullptr);
    }
    st.views.clear();

    for (const auto& [ctx, tc] : st.contexts) {
        if (tc.sig_init_ext) g_signal_handler_disconnect(ctx, tc.sig_init_ext);
        if (tc.sig_user_msg) g_signal_handler_disconnect(ctx, tc.sig_user_msg);
        g_object_weak_unref(G_OBJECT(ctx), on_context_finalized, nullptr);
    }
    st.contexts.clear();
    st.page_to_proc.clear();
    st.last_written_json.clear();

    if (const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR"); runtime_dir && runtime_dir[0] != '\0') {
        remove_report_file(runtime_dir, static_cast<uint64_t>(getpid()));
    }
}

#endif // !defined(CIRRUS_ACTIVITY_MONITOR_UNIT_TEST)

} // namespace cirrus::activity_monitor
