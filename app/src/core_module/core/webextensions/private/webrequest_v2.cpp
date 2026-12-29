#include <core/webextensions/private/webrequest_v2.h>
#include <core/webextensions/private/extra_apis.h>

#include <common/src/log.h>
#include <common/src/uri.h>
#include <rfl/json.hpp>

#include <algorithm>
#include <chrono>

namespace WebExtensions {

namespace {

double
now_timestamp_ms()
{
    using namespace std::chrono;
    return static_cast<double>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

bool
url_matches_webrequest_pattern(const std::string& pattern, const std::string& url)
{
    if(pattern.empty()) {
        return false;
    }
    const orion::Uri target_uri = orion::Uri::parse_strict(url.c_str());
    const std::string target_scheme = extra_detail::to_lower_ascii(target_uri.scheme());
    if(pattern == "<all_urls>") {
        return target_scheme == "http" || target_scheme == "https"
            || target_scheme == "ws" || target_scheme == "wss"
            || target_scheme == "ftp" || target_scheme == "file";
    }

    const size_t scheme_end = pattern.find("://");
    if(scheme_end == std::string::npos) {
        return false;
    }
    const std::string pat_scheme = extra_detail::to_lower_ascii(pattern.substr(0, scheme_end));
    if(pat_scheme == "*") {
        if(target_scheme != "http" && target_scheme != "https"
            && target_scheme != "ws" && target_scheme != "wss") {
            return false;
        }
    } else if(pat_scheme != target_scheme) {
        return false;
    }

    const std::string rest = pattern.substr(scheme_end + 3);
    const size_t slash = rest.find('/');
    std::string pat_host = extra_detail::to_lower_ascii(
        slash == std::string::npos ? rest : rest.substr(0, slash));
    const std::string pat_path = (slash == std::string::npos)
        ? std::string("/*")
        : rest.substr(slash);

    if(pat_scheme == "file") {
        std::string target_path = target_uri.path().empty() ? std::string("/") : target_uri.path();
        return extra_detail::wildcard_match_str(pat_path, target_path);
    }

    const std::string target_host = extra_detail::to_lower_ascii(extra_detail::uri_host(target_uri));
    if(target_host.empty() || pat_host.empty()) {
        return false;
    }
    if(pat_host.front() != '[') {
        if(const size_t colon = pat_host.rfind(':'); colon != std::string::npos) {
            pat_host.erase(colon);
        }
    }

    bool host_ok = false;
    if(pat_host == "*") {
        host_ok = true;
    } else if(pat_host.size() > 2 && pat_host[0] == '*' && pat_host[1] == '.') {
        const std::string suffix = pat_host.substr(2);
        if(target_host == suffix) {
            host_ok = true;
        } else if(target_host.size() > suffix.size()
            && target_host.compare(target_host.size() - suffix.size(), suffix.size(), suffix) == 0
            && target_host[target_host.size() - suffix.size() - 1] == '.') {
            host_ok = true;
        }
    } else {
        host_ok = (target_host == pat_host);
    }
    if(!host_ok) {
        return false;
    }

    std::string target_path = target_uri.path().empty() ? std::string("/") : target_uri.path();
    if(!target_uri.query().empty()) {
        target_path += "?";
        target_path += target_uri.query();
    }
    return extra_detail::wildcard_match_str(pat_path, target_path);
}

std::string
http_status_line(int status_code)
{
    if(status_code <= 0) {
        return "HTTP/1.1 200 OK";
    }
    switch(status_code) {
    case 200: return "HTTP/1.1 200 OK";
    case 204: return "HTTP/1.1 204 No Content";
    case 301: return "HTTP/1.1 301 Moved Permanently";
    case 302: return "HTTP/1.1 302 Found";
    case 304: return "HTTP/1.1 304 Not Modified";
    case 400: return "HTTP/1.1 400 Bad Request";
    case 401: return "HTTP/1.1 401 Unauthorized";
    case 403: return "HTTP/1.1 403 Forbidden";
    case 404: return "HTTP/1.1 404 Not Found";
    case 500: return "HTTP/1.1 500 Internal Server Error";
    default: return "HTTP/1.1 " + std::to_string(status_code);
    }
}

rfl::Generic
make_generic_request_details(
    const std::string& request_id,
    const std::string& url,
    const std::string& method,
    int frame_id,
    int parent_frame_id,
    int64_t tab_id,
    const std::string& resource_type,
    double ts,
    bool incognito,
    int status_code,
    const std::string& error_text)
{
    rfl::Generic::Object obj;
    obj["requestId"] = request_id;
    obj["url"] = url;
    obj["method"] = method;
    obj["frameId"] = frame_id;
    obj["parentFrameId"] = parent_frame_id;
    obj["tabId"] = static_cast<int>(tab_id);
    obj["type"] = resource_type;
    obj["timeStamp"] = ts;
    obj["documentLifecycle"] = std::string("active");
    obj["frameType"] = (frame_id == 0) ? std::string("outermost_frame") : std::string("sub_frame");
    obj["incognito"] = incognito;
    obj["thirdParty"] = false;
    if(status_code > 0) {
        obj["statusCode"] = status_code;
        obj["statusLine"] = http_status_line(status_code);
        obj["fromCache"] = false;
    }
    if(!error_text.empty()) {
        obj["error"] = error_text;
        obj["fromCache"] = false;
    }
    return rfl::Generic(std::move(obj));
}

} // namespace

void
WebRequestV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = std::move(profile_world);
}

WebRequestV2Impl::ParsedFilter
WebRequestV2Impl::parse_registration_filter(const std::string& arguments_json)
{
    ParsedFilter result;
    if(arguments_json.empty() || arguments_json == "{}") {
        return result;
    }
    auto parsed = rfl::json::read<rfl::Generic>(arguments_json);
    if(!parsed) {
        return result;
    }
    const auto* root = std::get_if<rfl::Generic::Object>(&parsed->get());
    if(!root) {
        return result;
    }

    if(const auto* filter_val = extra_detail::find_prop(*root, "filter")) {
        if(const auto* filter_obj = std::get_if<rfl::Generic::Object>(&filter_val->get())) {
            result.urls = extra_detail::get_string_array_prop(*filter_obj, "urls");
            for(const auto& t : extra_detail::get_string_array_prop(*filter_obj, "types")) {
                result.types.insert(t);
            }
            result.tab_id = extra_detail::get_int_prop(*filter_obj, "tabId");
            result.window_id = extra_detail::get_int_prop(*filter_obj, "windowId");
            result.incognito = extra_detail::get_bool_prop(*filter_obj, "incognito");
        }
    }

    for(const auto& spec : extra_detail::get_string_array_prop(*root, "extraInfoSpec")) {
        if(spec == "blocking") {
            result.blocking = true;
            break;
        }
    }

    return result;
}

bool
WebRequestV2Impl::matches_filter(
    const ParsedFilter& filter,
    const std::string& url,
    const std::string& resource_type,
    int64_t tab_id,
    int64_t window_id,
    bool incognito)
{
    if(filter.tab_id && *filter.tab_id >= 0 && *filter.tab_id != static_cast<int>(tab_id)) {
        return false;
    }
    if(filter.window_id && *filter.window_id >= 0 && *filter.window_id != static_cast<int>(window_id)) {
        return false;
    }
    if(filter.incognito && *filter.incognito != incognito) {
        return false;
    }
    if(!filter.types.empty() && !filter.types.contains(resource_type)) {
        return false;
    }
    if(!filter.urls.empty()) {
        bool any_url_match = false;
        for(const auto& pattern : filter.urls) {
            if(url_matches_webrequest_pattern(pattern, url)) {
                any_url_match = true;
                break;
            }
        }
        if(!any_url_match) {
            return false;
        }
    }
    return true;
}

bool
WebRequestV2Impl::is_catch_all_pattern(const std::string& pattern)
{
    const std::string lower = extra_detail::to_lower_ascii(pattern);
    return lower == "<all_urls>"
        || lower == "*://*/*"
        || lower == "http://*/*"
        || lower == "https://*/*"
        || lower == "*://*";
}

std::optional<std::string>
WebRequestV2Impl::match_pattern_to_webkit_regex(const std::string& pattern)
{
    if(pattern.empty() || !extra_detail::is_pure_ascii(pattern) || is_catch_all_pattern(pattern)) {
        return std::nullopt;
    }
    const size_t scheme_end = pattern.find("://");
    if(scheme_end == std::string::npos) {
        return std::nullopt;
    }
    const std::string pat_scheme = extra_detail::to_lower_ascii(pattern.substr(0, scheme_end));
    std::string regex = "^";
    if(pat_scheme == "*") {
        regex += "https?://";
    } else if(pat_scheme == "http" || pat_scheme == "https") {
        regex += pat_scheme + "://";
    } else {
        return std::nullopt;
    }

    const std::string rest = pattern.substr(scheme_end + 3);
    const size_t slash = rest.find('/');
    std::string pat_host = extra_detail::to_lower_ascii(
        slash == std::string::npos ? rest : rest.substr(0, slash));
    const std::string pat_path = (slash == std::string::npos)
        ? std::string("/*")
        : rest.substr(slash);

    if(pat_host.empty()) {
        return std::nullopt;
    }
    if(pat_host == "*") {
        regex += "[^/]+";
    } else if(pat_host.size() > 2 && pat_host[0] == '*' && pat_host[1] == '.') {
        regex += "([^/]+\\.)?" + extra_detail::escape_regex_literal(pat_host.substr(2)) + "(:[0-9]+)?";
    } else {
        regex += extra_detail::escape_regex_literal(pat_host) + "(:[0-9]+)?";
    }

    for(char c : pat_path) {
        if(c == '*') {
            regex += ".*";
        } else {
            switch(c) {
            case '.': case '+': case '?': case '^': case '$':
            case '(': case ')': case '[': case ']': case '{':
            case '}': case '\\': case '|':
                regex.push_back('\\');
                regex.push_back(c);
                break;
            default:
                regex.push_back(c);
                break;
            }
        }
    }
    if(!extra_detail::is_webkit_safe_regex(regex)) {
        return std::nullopt;
    }
    return regex;
}

std::string
WebRequestV2Impl::filter_id_for(const std::string& extension_id)
{
    return "webrequest:" + extension_id;
}

int64_t
WebRequestV2Impl::resolve_window_id_for_tab(int64_t tab_id) const
{
    if(tab_id <= 0) {
        return -1;
    }
    auto world = m_profile_world.lock();
    if(!world) {
        return -1;
    }
    const auto live_tab = world->tabs().to_live_tab(orion::TabId(tab_id));
    if(live_tab.window_live_id.value == 0) {
        return -1;
    }
    const auto live_win = world->windows().to_live_window(live_tab.window_live_id);
    return live_win.window_id.value > 0 ? live_win.window_id.value : -1;
}

void
WebRequestV2Impl::on_listener_event(
    const std::string& extension_id,
    const std::string& stage,
    const std::string& command,
    int listener_id,
    const std::string& script_world,
    const std::string& registration_arguments_json)
{
    const ListenerKey key{stage, script_world, listener_id};
    if(command == "add") {
        m_registrations[extension_id][key] = parse_registration_filter(registration_arguments_json);
    } else if(command == "remove") {
        auto ext_it = m_registrations.find(extension_id);
        if(ext_it != m_registrations.end()) {
            ext_it->second.erase(key);
            if(ext_it->second.empty()) {
                m_registrations.erase(ext_it);
            }
        }
    }

    if(stage == "onBeforeRequest") {
        rebuild_blocking_filter_for_extension(extension_id);
    }
}

void
WebRequestV2Impl::rebuild_blocking_filter_for_extension(const std::string& extension_id)
{
    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    if(!runtime) {
        return;
    }

    rfl::Generic::Array webkit_rules;
    auto ext_it = m_registrations.find(extension_id);
    if(ext_it != m_registrations.end()) {
        for(const auto& [key, filter] : ext_it->second) {
            if(std::get<0>(key) != "onBeforeRequest" || !filter.blocking) {
                continue;
            }
            std::vector<std::string> webkit_rtypes;
            for(const auto& rt : filter.types) {
                if(auto mapped = extra_detail::map_dnr_resource_type(rt)) {
                    webkit_rtypes.push_back(std::move(*mapped));
                }
            }
            std::sort(webkit_rtypes.begin(), webkit_rtypes.end());
            webkit_rtypes.erase(
                std::unique(webkit_rtypes.begin(), webkit_rtypes.end()),
                webkit_rtypes.end());

            for(const auto& pattern : filter.urls) {
                auto regex = match_pattern_to_webkit_regex(pattern);
                if(!regex) {
                    continue;
                }
                rfl::Generic::Object trigger;
                trigger["url-filter"] = *regex;
                if(!webkit_rtypes.empty()) {
                    rfl::Generic::Array arr;
                    for(const auto& t : webkit_rtypes) {
                        arr.emplace_back(t);
                    }
                    trigger["resource-type"] = std::move(arr);
                }
                rfl::Generic::Object action;
                action["type"] = std::string("block");
                rfl::Generic::Object rule;
                rule["trigger"] = std::move(trigger);
                rule["action"] = std::move(action);
                webkit_rules.emplace_back(std::move(rule));
            }
        }
    }

    if(webkit_rules.empty()) {
        if(runtime->platform_bridge().remove_dnr_filter) {
            runtime->platform_bridge().remove_dnr_filter(filter_id_for(extension_id));
        }
        return;
    }

    if(runtime->platform_bridge().apply_dnr_filter) {
        const std::string json = rfl::json::write(rfl::Generic(std::move(webkit_rules)));
        orion::log_debug(
            "WebExtensions WebRequest: applying blocking filter for {%s}",
            extension_id.c_str());
        runtime->platform_bridge().apply_dnr_filter(
            filter_id_for(extension_id), json, nullptr);
    }
}

void
WebRequestV2Impl::notify_web_request(
    const std::string& phase,
    int64_t tab_id,
    const std::string& url,
    const std::string& method,
    const std::string& resource_type,
    int status_code,
    const std::string& error)
{
    if(url.empty()) {
        return;
    }
    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    if(!runtime) {
        return;
    }
    const auto extensions = runtime->get_extensions();
    if(!extensions || extensions->empty()) {
        return;
    }

    const int64_t window_id = resolve_window_id_for_tab(tab_id);
    const bool incognito = runtime->private_mode() == orion::PrivateMode::yes;
    const std::string effective_method = method.empty() ? std::string("GET") : method;
    const std::string effective_type = resource_type.empty() ? std::string("other") : resource_type;
    const int frame_id = (effective_type == "main_frame") ? 0 : 1;
    const int parent_frame_id = (effective_type == "main_frame") ? -1 : 0;
    const std::string frame_type = (effective_type == "main_frame")
        ? std::string("outermost_frame")
        : std::string("sub_frame");
    const std::string request_id = std::to_string(m_next_request_id++);
    const double ts = now_timestamp_ms();

    auto pred = [&](orion::bridge::WebViewBridge&, const auto& registration) {
        const ParsedFilter filter = parse_registration_filter(registration.arguments_json);
        return matches_filter(filter, url, effective_type, tab_id, window_id, incognito);
    };

    auto dispatch_all = [&](auto& listener, const auto& details) {
        for(const auto& weak_ext : *extensions) {
            auto ext = weak_ext.lock();
            if(!ext) continue;
            listener.notify_extension_if(ext->extension_id().value, pred, details);
        }
    };

    if(phase == "onBeforeRequest") {
        if(onBeforeRequest.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        v2::WebRequestOnBeforeRequestDetailsStorage details;
        details.requestId = request_id;
        details.url = url;
        details.method = effective_method;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.tabId = static_cast<int>(tab_id);
        details.type = effective_type;
        details.timeStamp = ts;
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        details.incognito = incognito;
        details.thirdParty = false;
        dispatch_all(onBeforeRequest, v2::from_storage(details));
    } else if(phase == "onBeforeSendHeaders") {
        if(onBeforeSendHeaders.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        v2::WebRequestOnBeforeSendHeadersDetailsStorage details;
        details.requestId = request_id;
        details.url = url;
        details.method = effective_method;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.tabId = static_cast<int>(tab_id);
        details.type = effective_type;
        details.timeStamp = ts;
        details.requestHeaders = std::vector<rfl::Generic>{};
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        details.incognito = incognito;
        details.thirdParty = false;
        dispatch_all(onBeforeSendHeaders, v2::from_storage(details));
    } else if(phase == "onSendHeaders") {
        if(onSendHeaders.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        dispatch_all(onSendHeaders, make_generic_request_details(
            request_id, url, effective_method, frame_id, parent_frame_id,
            tab_id, effective_type, ts, incognito, 0, {}));
    } else if(phase == "onHeadersReceived") {
        if(onHeadersReceived.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        dispatch_all(onHeadersReceived, make_generic_request_details(
            request_id, url, effective_method, frame_id, parent_frame_id,
            tab_id, effective_type, ts, incognito, status_code > 0 ? status_code : 200, {}));
    } else if(phase == "onResponseStarted") {
        if(onResponseStarted.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        dispatch_all(onResponseStarted, make_generic_request_details(
            request_id, url, effective_method, frame_id, parent_frame_id,
            tab_id, effective_type, ts, incognito, status_code > 0 ? status_code : 200, {}));
    } else if(phase == "onBeforeRedirect") {
        if(onBeforeRedirect.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        dispatch_all(onBeforeRedirect, make_generic_request_details(
            request_id, url, effective_method, frame_id, parent_frame_id,
            tab_id, effective_type, ts, incognito, status_code > 0 ? status_code : 302, {}));
    } else if(phase == "onCompleted") {
        if(onCompleted.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        v2::WebRequestOnCompletedDetailsStorage details;
        details.requestId = request_id;
        details.url = url;
        details.method = effective_method;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.tabId = static_cast<int>(tab_id);
        details.type = effective_type;
        details.timeStamp = ts;
        details.fromCache = false;
        details.statusCode = status_code > 0 ? status_code : 200;
        details.statusLine = http_status_line(details.statusCode);
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        details.incognito = incognito;
        details.urlClassification = rfl::Generic(rfl::Generic::Object{});
        details.thirdParty = false;
        details.requestSize = 0;
        details.responseSize = 0;
        dispatch_all(onCompleted, v2::from_storage(details));
    } else if(phase == "onErrorOccurred") {
        if(onErrorOccurred.count_if([](orion::bridge::WebViewBridge&) { return true; }) == 0) return;
        dispatch_all(onErrorOccurred, make_generic_request_details(
            request_id, url, effective_method, frame_id, parent_frame_id,
            tab_id, effective_type, ts, incognito, 0,
            error.empty() ? std::string("net::ERR_FAILED") : error));
    }
}

WebExtensionWebRequestDecision
WebRequestV2Impl::evaluate_web_request_navigation(
    int64_t tab_id,
    const std::string& url,
    const std::string&,
    bool is_main_frame) const
{
    WebExtensionWebRequestDecision decision;
    if(url.empty() || m_registrations.empty()) {
        return decision;
    }

    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    const bool incognito = runtime && runtime->private_mode() == orion::PrivateMode::yes;
    const int64_t window_id = resolve_window_id_for_tab(tab_id);
    const std::string resource_type = is_main_frame ? "main_frame" : "sub_frame";

    for(const auto& [ext_id, listeners] : m_registrations) {
        for(const auto& [key, filter] : listeners) {
            if(std::get<0>(key) != "onBeforeRequest" || !filter.blocking) {
                continue;
            }
            if(filter.tab_id && *filter.tab_id >= 0 && *filter.tab_id != static_cast<int>(tab_id)) {
                continue;
            }
            if(filter.window_id && *filter.window_id >= 0 && *filter.window_id != static_cast<int>(window_id)) {
                continue;
            }
            if(filter.incognito && *filter.incognito != incognito) {
                continue;
            }
            if(!filter.types.empty() && !filter.types.contains(resource_type)) {
                continue;
            }
            for(const auto& pattern : filter.urls) {
                if(is_catch_all_pattern(pattern)) {
                    continue;
                }
                if(url_matches_webrequest_pattern(pattern, url)) {
                    decision.cancel = true;
                    return decision;
                }
            }
        }
    }
    return decision;
}

void
WebRequestV2Impl::reapply_all_filters()
{
    for(const auto& [ext_id, _] : m_registrations) {
        rebuild_blocking_filter_for_extension(ext_id);
    }
}

void
WebRequestV2Impl::clear_extension(const std::string& extension_id)
{
    m_registrations.erase(extension_id);
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime(); runtime && runtime->platform_bridge().remove_dnr_filter) {
            runtime->platform_bridge().remove_dnr_filter(filter_id_for(extension_id));
        }
    }
}

void
WebRequestV2Impl::clear_all()
{
    std::vector<std::string> ids;
    ids.reserve(m_registrations.size());
    for(const auto& [ext_id, _] : m_registrations) {
        ids.push_back(ext_id);
    }
    m_registrations.clear();
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime(); runtime && runtime->platform_bridge().remove_dnr_filter) {
            for(const auto& ext_id : ids) {
                runtime->platform_bridge().remove_dnr_filter(filter_id_for(ext_id));
            }
        }
    }
}

} // namespace WebExtensions
