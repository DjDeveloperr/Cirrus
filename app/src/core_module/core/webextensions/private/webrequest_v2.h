#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <core/core_api.h>
#include <core/webextensions/runtime.h>

namespace WebExtensions {

class WebExtension;

class WebRequestV2Impl : public v2::WebRequest {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    void on_listener_event(
        const std::string& extension_id,
        const std::string& stage,
        const std::string& command,
        int listener_id,
        const std::string& script_world,
        const std::string& registration_arguments_json);

    void notify_web_request(
        const std::string& phase,
        int64_t tab_id,
        const std::string& url,
        const std::string& method,
        const std::string& resource_type,
        int status_code = 0,
        const std::string& error = {});

    WebExtensionWebRequestDecision evaluate_web_request_navigation(
        int64_t tab_id,
        const std::string& url,
        const std::string& method,
        bool is_main_frame) const;

    void reapply_all_filters();
    void clear_extension(const std::string& extension_id);
    void clear_all();

private:
    struct ParsedFilter {
        std::vector<std::string> urls;
        std::set<std::string> types;
        std::optional<int> tab_id;
        std::optional<int> window_id;
        std::optional<bool> incognito;
        bool blocking = false;
    };

    using ListenerKey = std::tuple<std::string, std::string, int>; // (stage, script_world, listener_id)

    static ParsedFilter parse_registration_filter(const std::string& arguments_json);
    static bool matches_filter(
        const ParsedFilter& filter,
        const std::string& url,
        const std::string& resource_type,
        int64_t tab_id,
        int64_t window_id,
        bool incognito);
    static bool is_catch_all_pattern(const std::string& pattern);
    static std::optional<std::string> match_pattern_to_webkit_regex(const std::string& pattern);
    static std::string filter_id_for(const std::string& extension_id);

    int64_t resolve_window_id_for_tab(int64_t tab_id) const;
    void rebuild_blocking_filter_for_extension(const std::string& extension_id);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, std::map<ListenerKey, ParsedFilter>> m_registrations;
    uint64_t m_next_request_id = 1;
};

} // namespace WebExtensions
