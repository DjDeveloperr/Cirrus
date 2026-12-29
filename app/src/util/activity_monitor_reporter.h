#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#if !defined(CIRRUS_ACTIVITY_MONITOR_UNIT_TEST)
#include <webkit/webkit.h>
#endif

namespace cirrus::activity_monitor {

struct TabSnapshot {
    uint64_t webkit_process_id = 0;
    std::string uri;
    std::string title;
    bool is_playing_audio = false;
    bool is_private = false;
    bool is_mapped = false;
    uint64_t active_seq = 0;
};

// Pure helpers (unit-tested directly without spinning up GTK/WebKit).
uint64_t parse_webkit_process_id_from_cmdline(std::string_view cmdline_nul_separated) noexcept;
std::string extract_http_host(std::string_view uri);
std::string json_escape(std::string_view input);
std::string build_report_json(uint64_t owner_pid, const std::vector<TabSnapshot>& tabs);
std::string report_file_path(std::string_view runtime_dir, uint64_t owner_pid);
bool write_report_atomically(std::string_view runtime_dir, uint64_t owner_pid, std::string_view json_payload) noexcept;
void remove_report_file(std::string_view runtime_dir, uint64_t owner_pid) noexcept;
std::string find_web_extensions_dir();

#if !defined(CIRRUS_ACTIVITY_MONITOR_UNIT_TEST)
// GTK/WebKit main-thread hooks.
void attach_web_context(WebKitWebContext* context);
void track_web_view(WebKitWebView* web_view);
void shutdown();
#endif

} // namespace cirrus::activity_monitor
