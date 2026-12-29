#pragma once

#include <common/src/coroutine.h>
#include <common/src/dispatch.h>
#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/core_api.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/private/extra_apis.h>
#include <core/webextensions/private/tabs_v2.h>
#include <core/webextensions/runtime.h>
#include <rfl/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace WebExtensions {

namespace extended_detail {

inline std::optional<int64_t>
parse_int64(std::string_view sv)
{
    if(sv.empty()) return std::nullopt;
    int64_t value = 0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto res = std::from_chars(begin, end, value);
    if(res.ec != std::errc{} || res.ptr != end) {
        return std::nullopt;
    }
    return value;
}

inline double
now_epoch_ms()
{
    using namespace std::chrono;
    return static_cast<double>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

inline int64_t
now_epoch_seconds()
{
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

inline std::string
unix_seconds_to_iso8601(int64_t seconds)
{
    std::time_t t = static_cast<std::time_t>(seconds);
    std::tm utc_tm{};
#if defined(_WIN32)
    gmtime_s(&utc_tm, &t);
#else
    gmtime_r(&t, &utc_tm);
#endif
    char buf[96];
    std::snprintf(
        buf, sizeof(buf),
        "%04d-%02d-%02dT%02d:%02d:%02d.000Z",
        utc_tm.tm_year + 1900,
        utc_tm.tm_mon + 1,
        utc_tm.tm_mday,
        utc_tm.tm_hour,
        utc_tm.tm_min,
        utc_tm.tm_sec);
    return std::string(buf);
}

inline bool
contains_ci(const std::string& haystack, const std::string& needle)
{
    if(needle.empty()) return true;
    const std::string h = extra_detail::to_lower_ascii(haystack);
    const std::string n = extra_detail::to_lower_ascii(needle);
    return h.find(n) != std::string::npos;
}

inline std::optional<int64_t>
get_int64_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    const auto* v = extra_detail::find_prop(obj, key);
    if(!v) return std::nullopt;
    if(const auto* i = std::get_if<int64_t>(&v->get())) return *i;
    if(const auto* d = std::get_if<double>(&v->get())) {
        if(std::isfinite(*d)) return static_cast<int64_t>(*d);
    }
    if(const auto* s = std::get_if<std::string>(&v->get())) {
        return parse_int64(*s);
    }
    return std::nullopt;
}

inline rfl::Generic::Object
parse_args_object(const std::string& arguments_json)
{
    auto parsed = rfl::json::read<rfl::Generic>(arguments_json.empty() ? "{}" : arguments_json);
    if(parsed) {
        if(const auto* obj = std::get_if<rfl::Generic::Object>(&parsed->get())) {
            return *obj;
        }
    }
    return {};
}

inline std::string
sanitize_redirect_host_id(const std::string& extension_id)
{
    std::string out;
    out.reserve(extension_id.size());
    for(unsigned char c : extension_id) {
        if(std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
        } else if(c == '-' && !out.empty()) {
            out.push_back('-');
        }
    }
    while(!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    return out.empty() ? std::string("extension") : out;
}

inline std::string
normalize_extension_relative_path(const std::string& path)
{
    std::string out = path;
    while(!out.empty() && out.front() == '/') {
        out.erase(out.begin());
    }
    return out;
}

inline std::string
make_extension_uri(const WebExtension& extension, const std::string& raw_path)
{
    if(raw_path.empty()) return {};
    if(raw_path.find("://") != std::string::npos) {
        return raw_path;
    }
    return extension.resources().scheme() + "://"
        + extension.extension_id().value + "/"
        + normalize_extension_relative_path(raw_path);
}

inline std::vector<std::string>
expand_match_patterns(const std::vector<std::string>& matches)
{
    std::vector<std::string> out;
    for(const auto& m : matches) {
        if(m == "<all_urls>") {
            out.push_back("*://*/*");
            out.push_back("file://*/*");
            out.push_back("ftp://*/*");
        } else if(!m.empty()) {
            out.push_back(m);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace extended_detail

// ============================================================================
// 1. chrome.bookmarks / browser.bookmarks
// ============================================================================

class BookmarksApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void initialize_observers()
    {
        auto world = m_profile_world.lock();
        if(!world) return;
        if(!m_bookmarks_observer) {
            m_bookmarks_observer = world->core_api().bookmarks_change().add_observer(
                [this, profile_world = m_profile_world](const orion::BookmarksChange& change) {
                    auto locked = profile_world.lock();
                    if(!locked || !locked->runtime()) return;
                    const auto pid = locked->runtime()->profile_id();
                    for(const auto& b : change.created) {
                        if(b.profile_id != pid) continue;
                        onCreated.notify(bookmark_node_id(b.id), make_bookmark_node(b, 0));
                    }
                    for(const auto& b : change.updated) {
                        if(b.profile_id != pid) continue;
                        rfl::Generic::Object info;
                        info["title"] = b.name;
                        info["url"] = b.address;
                        onChanged.notify(bookmark_node_id(b.id), rfl::Generic(std::move(info)));
                    }
                    for(const auto& id : change.deleted) {
                        rfl::Generic::Object info;
                        info["parentId"] = std::string("0");
                        info["index"] = 0;
                        rfl::Generic::Object node;
                        node["id"] = bookmark_node_id(id);
                        node["title"] = std::string();
                        info["node"] = std::move(node);
                        onRemoved.notify(bookmark_node_id(id), rfl::Generic(std::move(info)));
                    }
                });
        }
        if(!m_folders_observer) {
            m_folders_observer = world->core_api().bookmark_folders_change().add_observer(
                [this, profile_world = m_profile_world](const orion::BookmarkFoldersChange& change) {
                    auto locked = profile_world.lock();
                    if(!locked || !locked->runtime()) return;
                    const auto pid = locked->runtime()->profile_id();
                    for(const auto& f : change.created) {
                        if(f.profile_id != pid) continue;
                        onCreated.notify(folder_node_id(f.id), make_folder_node(f, 0, std::nullopt));
                    }
                    for(const auto& f : change.updated) {
                        if(f.profile_id != pid) continue;
                        rfl::Generic::Object info;
                        info["title"] = f.name;
                        onChanged.notify(folder_node_id(f.id), rfl::Generic(std::move(info)));
                    }
                    for(const auto& id : change.deleted) {
                        rfl::Generic::Object info;
                        info["parentId"] = std::string("0");
                        info["index"] = 0;
                        rfl::Generic::Object node;
                        node["id"] = folder_node_id(id);
                        node["title"] = std::string();
                        info["node"] = std::move(node);
                        onRemoved.notify(folder_node_id(id), rfl::Generic(std::move(info)));
                    }
                });
        }
    }

    void cleanup()
    {
        auto world = m_profile_world.lock();
        if(world) {
            if(m_bookmarks_observer) {
                world->core_api().bookmarks_change().remove_observer(*m_bookmarks_observer);
                m_bookmarks_observer.reset();
            }
            if(m_folders_observer) {
                world->core_api().bookmark_folders_change().remove_observer(*m_folders_observer);
                m_folders_observer.reset();
            }
        }
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "get") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            std::vector<std::string> ids;
            if(const auto* v = extra_detail::find_prop(args, "idOrIdList")) {
                if(const auto* s = std::get_if<std::string>(&v->get())) {
                    ids.push_back(*s);
                } else if(const auto* arr = std::get_if<rfl::Generic::Array>(&v->get())) {
                    for(const auto& item : *arr) {
                        if(const auto* s2 = std::get_if<std::string>(&item.get())) {
                            ids.push_back(*s2);
                        }
                    }
                }
            }
            get_async(m_profile_world, std::move(promise), std::move(ids));
            return true;
        }
        if(function == "getTree") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            get_tree_async(m_profile_world, std::move(promise), std::nullopt);
            return true;
        }
        if(function == "getSubTree") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const std::string id = extra_detail::get_string_prop(args, "id").value_or("0");
            get_tree_async(m_profile_world, std::move(promise), id);
            return true;
        }
        if(function == "getChildren") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const std::string id = extra_detail::get_string_prop(args, "id").value_or("0");
            get_children_async(m_profile_world, std::move(promise), id);
            return true;
        }
        if(function == "getRecent") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const int count = extra_detail::get_int_prop(args, "numberOfItems").value_or(10);
            if(count <= 0) {
                promise.reject("numberOfItems must be positive");
                return true;
            }
            get_recent_async(m_profile_world, std::move(promise), count);
            return true;
        }
        if(function == "search") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            std::optional<std::string> query_text;
            std::optional<std::string> url_filter;
            std::optional<std::string> title_filter;
            if(const auto* q = extra_detail::find_prop(args, "query")) {
                if(const auto* s = std::get_if<std::string>(&q->get())) {
                    query_text = *s;
                } else if(const auto* obj = std::get_if<rfl::Generic::Object>(&q->get())) {
                    query_text = extra_detail::get_string_prop(*obj, "query");
                    url_filter = extra_detail::get_string_prop(*obj, "url");
                    title_filter = extra_detail::get_string_prop(*obj, "title");
                }
            }
            search_async(
                m_profile_world, std::move(promise),
                std::move(query_text), std::move(url_filter), std::move(title_filter));
            return true;
        }
        if(function == "create") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "bookmark")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            create_async(
                m_profile_world, std::move(promise),
                extra_detail::get_string_prop(details, "parentId"),
                extra_detail::get_string_prop(details, "title").value_or(""),
                extra_detail::get_string_prop(details, "url"),
                extra_detail::get_int_prop(details, "index"));
            return true;
        }
        if(function == "update") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extra_detail::get_string_prop(args, "id");
            if(!id || id->empty()) {
                promise.reject("bookmarks.update requires id");
                return true;
            }
            rfl::Generic::Object changes;
            if(const auto* v = extra_detail::find_prop(args, "changes")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    changes = *obj;
                }
            }
            update_async(
                m_profile_world, std::move(promise), *id,
                extra_detail::get_string_prop(changes, "title"),
                extra_detail::get_string_prop(changes, "url"));
            return true;
        }
        if(function == "move") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extra_detail::get_string_prop(args, "id");
            if(!id || id->empty()) {
                promise.reject("bookmarks.move requires id");
                return true;
            }
            rfl::Generic::Object dest;
            if(const auto* v = extra_detail::find_prop(args, "destination")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    dest = *obj;
                }
            }
            move_async(
                m_profile_world, std::move(promise), *id,
                extra_detail::get_string_prop(dest, "parentId"),
                extra_detail::get_int_prop(dest, "index"));
            return true;
        }
        if(function == "remove" || function == "removeTree") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extra_detail::get_string_prop(args, "id");
            if(!id || id->empty()) {
                promise.reject("bookmarks." + function + " requires id");
                return true;
            }
            remove_async(m_profile_world, std::move(promise), *id, function == "removeTree");
            return true;
        }

        error = "Unknown Bookmarks function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto dispatch_ev = [&](auto& l) {
            if(command == "add") {
                l.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                l.removeListener(webview, listener, script_world);
                return true;
            }
            return false;
        };
        if(event == "onCreated") return dispatch_ev(onCreated);
        if(event == "onRemoved") return dispatch_ev(onRemoved);
        if(event == "onChanged") return dispatch_ev(onChanged);
        if(event == "onMoved") return dispatch_ev(onMoved);
        error = "Unknown Bookmarks event: " + event;
        return false;
    }

    v2::Listener<std::string, rfl::Generic> onCreated;
    v2::Listener<std::string, rfl::Generic> onRemoved;
    v2::Listener<std::string, rfl::Generic> onChanged;
    v2::Listener<std::string, rfl::Generic> onMoved;

private:
    struct ParsedNodeRef {
        bool is_root = false;
        bool is_folder = false;
        bool is_bookmark = false;
        int64_t id = 0;
    };

    static std::string folder_node_id(orion::BookmarkFolderId id)
    {
        return id.value == 0 ? std::string("0") : ("f" + std::to_string(id.value));
    }

    static std::string bookmark_node_id(orion::BookmarkId id)
    {
        return "b" + std::to_string(id.value);
    }

    static ParsedNodeRef parse_node_id(
        const std::string& raw,
        const std::vector<orion::BookmarkFolderDto>& folders,
        const std::vector<orion::BookmarkDto>& bookmarks)
    {
        ParsedNodeRef ref;
        if(raw.empty() || raw == "0") {
            ref.is_root = true;
            ref.is_folder = true;
            ref.id = 0;
            return ref;
        }
        if(raw == "1") {
            for(const auto& f : folders) {
                if(f.type == orion::BookmarkFolderType::bookmarks_bar) {
                    ref.is_folder = true;
                    ref.id = f.id.value;
                    return ref;
                }
            }
        }
        if(raw == "2") {
            for(const auto& f : folders) {
                if(f.type == orion::BookmarkFolderType::favorites) {
                    ref.is_folder = true;
                    ref.id = f.id.value;
                    return ref;
                }
            }
        }
        if(raw.size() >= 2 && raw[0] == 'f') {
            if(auto v = extended_detail::parse_int64(std::string_view(raw).substr(1))) {
                ref.is_folder = true;
                ref.id = *v;
                return ref;
            }
        }
        if(raw.size() >= 2 && raw[0] == 'b') {
            if(auto v = extended_detail::parse_int64(std::string_view(raw).substr(1))) {
                ref.is_bookmark = true;
                ref.id = *v;
                return ref;
            }
        }
        if(auto v = extended_detail::parse_int64(raw)) {
            for(const auto& f : folders) {
                if(f.id.value == *v) {
                    ref.is_folder = true;
                    ref.id = *v;
                    return ref;
                }
            }
            for(const auto& b : bookmarks) {
                if(b.id.value == *v) {
                    ref.is_bookmark = true;
                    ref.id = *v;
                    return ref;
                }
            }
        }
        return ref;
    }

    static rfl::Generic make_bookmark_node(const orion::BookmarkDto& b, int index)
    {
        rfl::Generic::Object obj;
        obj["id"] = bookmark_node_id(b.id);
        obj["parentId"] = folder_node_id(b.parent_folder_id);
        obj["index"] = index;
        obj["title"] = b.name;
        obj["url"] = b.address;
        obj["dateAdded"] = 0.0;
        return rfl::Generic(std::move(obj));
    }

    static rfl::Generic make_folder_node(
        const orion::BookmarkFolderDto& f,
        int index,
        std::optional<rfl::Generic::Array> children)
    {
        rfl::Generic::Object obj;
        obj["id"] = folder_node_id(f.id);
        obj["parentId"] = folder_node_id(f.parent_folder_id);
        obj["index"] = index;
        obj["title"] = f.name;
        obj["dateAdded"] = 0.0;
        obj["dateGroupModified"] = 0.0;
        if(children) {
            obj["children"] = std::move(*children);
        }
        return rfl::Generic(std::move(obj));
    }

    static rfl::Generic make_root_node(std::optional<rfl::Generic::Array> children)
    {
        rfl::Generic::Object obj;
        obj["id"] = std::string("0");
        obj["title"] = std::string();
        obj["dateAdded"] = 0.0;
        if(children) {
            obj["children"] = std::move(*children);
        }
        return rfl::Generic(std::move(obj));
    }

    struct OrderedChild {
        bool is_folder = false;
        double seq_num = 0.0;
        size_t idx = 0;
    };

    static std::vector<OrderedChild> sorted_children_of(
        int64_t parent_id,
        const std::vector<orion::BookmarkFolderDto>& folders,
        const std::vector<orion::BookmarkDto>& bookmarks)
    {
        std::vector<OrderedChild> out;
        for(size_t i = 0; i < folders.size(); ++i) {
            if(folders[i].parent_folder_id.value == parent_id) {
                out.push_back({true, folders[i].seq_num, i});
            }
        }
        for(size_t i = 0; i < bookmarks.size(); ++i) {
            if(bookmarks[i].parent_folder_id.value == parent_id) {
                out.push_back({false, bookmarks[i].seq_num, i});
            }
        }
        std::stable_sort(out.begin(), out.end(), [](const OrderedChild& a, const OrderedChild& b) {
            return a.seq_num < b.seq_num;
        });
        return out;
    }

    static rfl::Generic::Array build_children_recursive(
        int64_t parent_id,
        const std::vector<orion::BookmarkFolderDto>& folders,
        const std::vector<orion::BookmarkDto>& bookmarks,
        int depth = 0)
    {
        rfl::Generic::Array arr;
        if(depth > 64) return arr;
        const auto children = sorted_children_of(parent_id, folders, bookmarks);
        int idx = 0;
        for(const auto& ch : children) {
            if(ch.is_folder) {
                const auto& f = folders[ch.idx];
                arr.push_back(make_folder_node(
                    f, idx++, build_children_recursive(f.id.value, folders, bookmarks, depth + 1)));
            } else {
                arr.push_back(make_bookmark_node(bookmarks[ch.idx], idx++));
            }
        }
        return arr;
    }

    static int find_index_in_parent(
        int64_t parent_id,
        bool is_folder,
        int64_t target_id,
        const std::vector<orion::BookmarkFolderDto>& folders,
        const std::vector<orion::BookmarkDto>& bookmarks)
    {
        const auto children = sorted_children_of(parent_id, folders, bookmarks);
        int idx = 0;
        for(const auto& ch : children) {
            if(ch.is_folder == is_folder) {
                const int64_t cid = is_folder ? folders[ch.idx].id.value : bookmarks[ch.idx].id.value;
                if(cid == target_id) return idx;
            }
            ++idx;
        }
        return 0;
    }

    detached_task get_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        std::vector<std::string> ids)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        std::vector<rfl::Generic> out;
        for(const auto& id : ids) {
            const auto ref = parse_node_id(id, folders_reply.folders, bookmarks_reply.bookmarks);
            if(ref.is_root) {
                out.push_back(make_root_node(std::nullopt));
            } else if(ref.is_folder) {
                for(const auto& f : folders_reply.folders) {
                    if(f.id.value == ref.id) {
                        const int idx = find_index_in_parent(
                            f.parent_folder_id.value, true, f.id.value,
                            folders_reply.folders, bookmarks_reply.bookmarks);
                        out.push_back(make_folder_node(f, idx, std::nullopt));
                        break;
                    }
                }
            } else if(ref.is_bookmark) {
                for(const auto& b : bookmarks_reply.bookmarks) {
                    if(b.id.value == ref.id) {
                        const int idx = find_index_in_parent(
                            b.parent_folder_id.value, false, b.id.value,
                            folders_reply.folders, bookmarks_reply.bookmarks);
                        out.push_back(make_bookmark_node(b, idx));
                        break;
                    }
                }
            }
        }
        if(out.empty() && !ids.empty()) {
            promise.reject("Can't find bookmark for id.");
            co_return;
        }
        promise.resolve(out);
        co_return;
    }

    detached_task get_tree_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        std::optional<std::string> subtree_id)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        if(!subtree_id || *subtree_id == "0") {
            auto children = build_children_recursive(0, folders_reply.folders, bookmarks_reply.bookmarks);
            promise.resolve(std::vector<rfl::Generic>{make_root_node(std::move(children))});
            co_return;
        }

        const auto ref = parse_node_id(*subtree_id, folders_reply.folders, bookmarks_reply.bookmarks);
        if(ref.is_folder) {
            for(const auto& f : folders_reply.folders) {
                if(f.id.value == ref.id) {
                    const int idx = find_index_in_parent(
                        f.parent_folder_id.value, true, f.id.value,
                        folders_reply.folders, bookmarks_reply.bookmarks);
                    auto children = build_children_recursive(f.id.value, folders_reply.folders, bookmarks_reply.bookmarks);
                    promise.resolve(std::vector<rfl::Generic>{make_folder_node(f, idx, std::move(children))});
                    co_return;
                }
            }
        } else if(ref.is_bookmark) {
            for(const auto& b : bookmarks_reply.bookmarks) {
                if(b.id.value == ref.id) {
                    const int idx = find_index_in_parent(
                        b.parent_folder_id.value, false, b.id.value,
                        folders_reply.folders, bookmarks_reply.bookmarks);
                    promise.resolve(std::vector<rfl::Generic>{make_bookmark_node(b, idx)});
                    co_return;
                }
            }
        }
        promise.reject("Can't find bookmark for id: " + *subtree_id);
        co_return;
    }

    detached_task get_children_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        std::string id)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        const auto ref = parse_node_id(id, folders_reply.folders, bookmarks_reply.bookmarks);
        if(!ref.is_folder) {
            promise.resolve(std::vector<rfl::Generic>{});
            co_return;
        }
        const auto children = sorted_children_of(ref.id, folders_reply.folders, bookmarks_reply.bookmarks);
        std::vector<rfl::Generic> out;
        int idx = 0;
        for(const auto& ch : children) {
            if(ch.is_folder) {
                out.push_back(make_folder_node(folders_reply.folders[ch.idx], idx++, std::nullopt));
            } else {
                out.push_back(make_bookmark_node(bookmarks_reply.bookmarks[ch.idx], idx++));
            }
        }
        promise.resolve(out);
        co_return;
    }

    detached_task get_recent_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        int number_of_items)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        bq.order_by = orion::BookmarkOrderByMode::created_at_desc;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        std::vector<rfl::Generic> out;
        for(const auto& b : reply.bookmarks) {
            if(static_cast<int>(out.size()) >= number_of_items) break;
            out.push_back(make_bookmark_node(b, static_cast<int>(out.size())));
        }
        promise.resolve(out);
        co_return;
    }

    detached_task search_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        std::optional<std::string> query_text,
        std::optional<std::string> url_filter,
        std::optional<std::string> title_filter)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        std::vector<rfl::Generic> out;
        for(const auto& b : bookmarks_reply.bookmarks) {
            if(url_filter && b.address != *url_filter) continue;
            if(title_filter && b.name != *title_filter) continue;
            if(query_text && !query_text->empty()) {
                if(!extended_detail::contains_ci(b.name, *query_text)
                    && !extended_detail::contains_ci(b.address, *query_text)) {
                    continue;
                }
            }
            out.push_back(make_bookmark_node(b, 0));
        }
        if(!url_filter) {
            for(const auto& f : folders_reply.folders) {
                if(title_filter && f.name != *title_filter) continue;
                if(query_text && !query_text->empty() && !extended_detail::contains_ci(f.name, *query_text)) {
                    continue;
                }
                out.push_back(make_folder_node(f, 0, std::nullopt));
            }
        }
        promise.resolve(out);
        co_return;
    }

    detached_task create_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        std::optional<std::string> parent_id_str,
        std::string title,
        std::optional<std::string> url,
        std::optional<int> index)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        int64_t target_parent_id = 0;
        if(parent_id_str && !parent_id_str->empty()) {
            const auto ref = parse_node_id(*parent_id_str, folders_reply.folders, {});
            if(ref.is_folder) {
                target_parent_id = ref.id;
            }
        }

        if(url && !url->empty()) {
            orion::CreateBookmarkQuery q;
            q.profile_id = pid;
            q.name = title;
            q.address = *url;
            q.parent_folder_id = orion::BookmarkFolderId(target_parent_id);
            const auto reply = co_await async(
                invoke(api, &orion::CoreApi::create_bookmark), q);
            if(profile_world.expired()) co_return;
            if(reply.err) {
                promise.reject(reply.err.message());
                co_return;
            }
            orion::BookmarkDto dto;
            dto.id = reply.bookmark_id;
            dto.profile_id = pid;
            dto.name = title;
            dto.address = *url;
            dto.parent_folder_id = orion::BookmarkFolderId(target_parent_id);
            promise.resolve(make_bookmark_node(dto, index.value_or(0)));
        } else {
            orion::CreateBookmarkFolderQuery q;
            q.profile_id = pid;
            q.name = title;
            q.parent_folder_id = orion::BookmarkFolderId(target_parent_id);
            const auto reply = co_await async(
                invoke(api, &orion::CoreApi::create_bookmark_folder), q);
            if(profile_world.expired()) co_return;
            if(reply.err) {
                promise.reject(reply.err.message());
                co_return;
            }
            orion::BookmarkFolderDto dto;
            dto.id = reply.folder_id;
            dto.profile_id = pid;
            dto.name = title;
            dto.parent_folder_id = orion::BookmarkFolderId(target_parent_id);
            promise.resolve(make_folder_node(dto, index.value_or(0), std::nullopt));
        }
        co_return;
    }

    detached_task update_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        std::string id_str,
        std::optional<std::string> title,
        std::optional<std::string> url)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        const auto ref = parse_node_id(id_str, folders_reply.folders, bookmarks_reply.bookmarks);
        if(ref.is_bookmark) {
            orion::UpdateBookmarkQuery q;
            q.id = orion::BookmarkId(ref.id);
            if(title) {
                q.update_name = true;
                q.name = *title;
            }
            if(url) {
                q.update_address = true;
                q.address = *url;
            }
            const auto err = co_await async(invoke(api, &orion::CoreApi::update_bookmark), q);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            orion::GetBookmarksQuery gq;
            gq.ids = {orion::BookmarkId(ref.id)};
            const auto fetched = co_await async(invoke(api, &orion::CoreApi::get_bookmarks), gq);
            if(profile_world.expired()) co_return;
            if(fetched.bookmarks.empty()) {
                promise.reject("Bookmark not found after update");
                co_return;
            }
            promise.resolve(make_bookmark_node(fetched.bookmarks.front(), 0));
            co_return;
        }
        if(ref.is_folder && !ref.is_root) {
            orion::UpdateBookmarkFolderQuery q;
            q.id = orion::BookmarkFolderId(ref.id);
            if(title) {
                q.update_name = true;
                q.name = *title;
            }
            const auto err = co_await async(invoke(api, &orion::CoreApi::update_bookmark_folder), q);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            const auto fetched = co_await async(
                invoke(api, &orion::CoreApi::get_bookmark_folders),
                std::vector<orion::BookmarkFolderId>{orion::BookmarkFolderId(ref.id)});
            if(profile_world.expired()) co_return;
            if(fetched.folders.empty()) {
                promise.reject("Bookmark folder not found after update");
                co_return;
            }
            promise.resolve(make_folder_node(fetched.folders.front(), 0, std::nullopt));
            co_return;
        }
        promise.reject("Can't find bookmark for id: " + id_str);
        co_return;
    }

    detached_task move_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        std::string id_str,
        std::optional<std::string> parent_id_str,
        std::optional<int> index)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        const auto ref = parse_node_id(id_str, folders_reply.folders, bookmarks_reply.bookmarks);
        if(!ref.is_bookmark && !(ref.is_folder && !ref.is_root)) {
            promise.reject("Can't find bookmark for id: " + id_str);
            co_return;
        }

        int64_t old_parent_id = 0;
        if(ref.is_bookmark) {
            for(const auto& b : bookmarks_reply.bookmarks) {
                if(b.id.value == ref.id) {
                    old_parent_id = b.parent_folder_id.value;
                    break;
                }
            }
        } else {
            for(const auto& f : folders_reply.folders) {
                if(f.id.value == ref.id) {
                    old_parent_id = f.parent_folder_id.value;
                    break;
                }
            }
        }
        const int old_index = find_index_in_parent(
            old_parent_id, ref.is_folder, ref.id, folders_reply.folders, bookmarks_reply.bookmarks);

        int64_t target_parent_id = old_parent_id;
        if(parent_id_str && !parent_id_str->empty()) {
            const auto pref = parse_node_id(*parent_id_str, folders_reply.folders, bookmarks_reply.bookmarks);
            if(pref.is_folder) {
                target_parent_id = pref.id;
            }
        }

        orion::BookmarkId next_bm(0);
        orion::BookmarkFolderId next_folder(0);
        const auto dest_children = sorted_children_of(
            target_parent_id, folders_reply.folders, bookmarks_reply.bookmarks);
        int resolved_index = static_cast<int>(dest_children.size());
        if(index && *index >= 0 && static_cast<size_t>(*index) < dest_children.size()) {
            const auto& target_ch = dest_children[static_cast<size_t>(*index)];
            if(target_ch.is_folder) {
                next_folder = folders_reply.folders[target_ch.idx].id;
            } else {
                next_bm = bookmarks_reply.bookmarks[target_ch.idx].id;
            }
            resolved_index = *index;
        }

        if(ref.is_bookmark) {
            orion::MoveBookmarkQuery q;
            q.bookmark_id = orion::BookmarkId(ref.id);
            q.target_parent_folder_id = orion::BookmarkFolderId(target_parent_id);
            q.next_bookmark_id = next_bm;
            q.next_folder_id = next_folder;
            const auto err = co_await async(invoke(api, &orion::CoreApi::move_bookmark), q);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            orion::GetBookmarksQuery gq;
            gq.ids = {orion::BookmarkId(ref.id)};
            const auto fetched = co_await async(invoke(api, &orion::CoreApi::get_bookmarks), gq);
            if(profile_world.expired()) co_return;
            rfl::Generic::Object move_info;
            move_info["parentId"] = folder_node_id(orion::BookmarkFolderId(target_parent_id));
            move_info["index"] = resolved_index;
            move_info["oldParentId"] = folder_node_id(orion::BookmarkFolderId(old_parent_id));
            move_info["oldIndex"] = old_index;
            onMoved.notify(bookmark_node_id(orion::BookmarkId(ref.id)), rfl::Generic(std::move(move_info)));
            if(fetched.bookmarks.empty()) {
                promise.reject("Bookmark not found after move");
                co_return;
            }
            promise.resolve(make_bookmark_node(fetched.bookmarks.front(), resolved_index));
        } else {
            orion::MoveBookmarkFolderQuery q;
            q.folder_id = orion::BookmarkFolderId(ref.id);
            q.target_parent_folder_id = orion::BookmarkFolderId(target_parent_id);
            q.next_bookmark_id = next_bm;
            q.next_folder_id = next_folder;
            const auto err = co_await async(invoke(api, &orion::CoreApi::move_bookmark_folder), q);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            const auto fetched = co_await async(
                invoke(api, &orion::CoreApi::get_bookmark_folders),
                std::vector<orion::BookmarkFolderId>{orion::BookmarkFolderId(ref.id)});
            if(profile_world.expired()) co_return;
            rfl::Generic::Object move_info;
            move_info["parentId"] = folder_node_id(orion::BookmarkFolderId(target_parent_id));
            move_info["index"] = resolved_index;
            move_info["oldParentId"] = folder_node_id(orion::BookmarkFolderId(old_parent_id));
            move_info["oldIndex"] = old_index;
            onMoved.notify(folder_node_id(orion::BookmarkFolderId(ref.id)), rfl::Generic(std::move(move_info)));
            if(fetched.folders.empty()) {
                promise.reject("Folder not found after move");
                co_return;
            }
            promise.resolve(make_folder_node(fetched.folders.front(), resolved_index, std::nullopt));
        }
        co_return;
    }

    detached_task remove_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        std::string id_str,
        bool recursive)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        const auto folders_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmark_folders_by_query), pid);
        orion::GetBookmarksByQuery bq;
        bq.profile_id = pid;
        const auto bookmarks_reply = co_await async(
            invoke(api, &orion::CoreApi::get_bookmarks_by_query), bq);
        if(profile_world.expired()) co_return;

        const auto ref = parse_node_id(id_str, folders_reply.folders, bookmarks_reply.bookmarks);
        if(ref.is_root) {
            promise.reject("Cannot remove root bookmark folder");
            co_return;
        }
        if(ref.is_bookmark) {
            const auto err = co_await async(
                invoke(api, &orion::CoreApi::delete_bookmarks),
                std::vector<orion::BookmarkId>{orion::BookmarkId(ref.id)});
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            promise.resolve();
            co_return;
        }
        if(ref.is_folder) {
            const auto direct_children = sorted_children_of(
                ref.id, folders_reply.folders, bookmarks_reply.bookmarks);
            if(!recursive && !direct_children.empty()) {
                promise.reject("Cannot remove a non-empty folder (use removeTree)");
                co_return;
            }
            // Collect descendant bookmarks and folders if recursive.
            std::vector<orion::BookmarkFolderId> folder_ids;
            std::vector<orion::BookmarkId> bookmark_ids;
            std::vector<int64_t> queue{ref.id};
            std::set<int64_t> visited{ref.id};
            while(!queue.empty()) {
                const int64_t cur = queue.back();
                queue.pop_back();
                folder_ids.push_back(orion::BookmarkFolderId(cur));
                for(const auto& b : bookmarks_reply.bookmarks) {
                    if(b.parent_folder_id.value == cur) {
                        bookmark_ids.push_back(b.id);
                    }
                }
                for(const auto& f : folders_reply.folders) {
                    if(f.parent_folder_id.value == cur && visited.insert(f.id.value).second) {
                        queue.push_back(f.id.value);
                    }
                }
            }
            if(!bookmark_ids.empty()) {
                co_await async(invoke(api, &orion::CoreApi::delete_bookmarks), bookmark_ids);
            }
            std::reverse(folder_ids.begin(), folder_ids.end());
            const auto err = co_await async(
                invoke(api, &orion::CoreApi::delete_bookmark_folders), folder_ids);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            promise.resolve();
            co_return;
        }
        promise.reject("Can't find bookmark for id: " + id_str);
        co_return;
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::optional<orion::ObserverId> m_bookmarks_observer;
    std::optional<orion::ObserverId> m_folders_observer;
};

// ============================================================================
// 2. chrome.history / browser.history
// ============================================================================

class HistoryApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void initialize_observers()
    {
        auto world = m_profile_world.lock();
        if(!world || m_history_observer) return;
        m_history_observer = world->core_api().history_entries_change().add_observer(
            [this, profile_world = m_profile_world](const orion::HistoryEntriesChange& change) {
                auto locked = profile_world.lock();
                if(!locked || !locked->runtime()) return;
                const auto pid = locked->runtime()->profile_id();
                for(const auto& entry : change.created) {
                    if(entry.profile_id != pid) continue;
                    onVisited.notify(make_history_item(entry, 1));
                }
                if(!change.deleted.empty()) {
                    rfl::Generic::Object removed;
                    removed["allHistory"] = false;
                    removed["urls"] = rfl::Generic::Array{};
                    onVisitRemoved.notify(rfl::Generic(std::move(removed)));
                }
            });
    }

    void cleanup()
    {
        auto world = m_profile_world.lock();
        if(world && m_history_observer) {
            world->core_api().history_entries_change().remove_observer(*m_history_observer);
            m_history_observer.reset();
        }
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "search") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object query;
            if(const auto* v = extra_detail::find_prop(args, "query")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    query = *obj;
                }
            }
            const std::string text = extra_detail::get_string_prop(query, "text").value_or("");
            const double default_start = std::max(0.0, extended_detail::now_epoch_ms() - 24.0 * 3600.0 * 1000.0);
            const double start_time = extra_detail::get_double_prop(query, "startTime").value_or(default_start);
            const std::optional<double> end_time = extra_detail::get_double_prop(query, "endTime");
            const int max_results = std::max(1, extra_detail::get_int_prop(query, "maxResults").value_or(100));
            search_async(m_profile_world, std::move(promise), text, start_time, end_time, max_results);
            return true;
        }
        if(function == "getVisits") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto url = extra_detail::get_string_prop(details, "url");
            if(!url || url->empty()) {
                promise.reject("history.getVisits requires details.url");
                return true;
            }
            get_visits_async(m_profile_world, std::move(promise), *url);
            return true;
        }
        if(function == "addUrl") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto url = extra_detail::get_string_prop(details, "url");
            if(!url || url->empty()) {
                promise.reject("history.addUrl requires details.url");
                return true;
            }
            const std::string title = extra_detail::get_string_prop(details, "title").value_or(*url);
            add_url_async(m_profile_world, std::move(promise), *url, title);
            return true;
        }
        if(function == "deleteUrl") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto url = extra_detail::get_string_prop(details, "url");
            if(!url || url->empty()) {
                promise.reject("history.deleteUrl requires details.url");
                return true;
            }
            delete_url_async(m_profile_world, std::move(promise), *url);
            return true;
        }
        if(function == "deleteRange") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object range;
            if(const auto* v = extra_detail::find_prop(args, "range")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    range = *obj;
                }
            }
            const auto start_time = extra_detail::get_double_prop(range, "startTime");
            const auto end_time = extra_detail::get_double_prop(range, "endTime");
            if(!start_time || !end_time) {
                promise.reject("history.deleteRange requires startTime and endTime");
                return true;
            }
            delete_range_async(m_profile_world, std::move(promise), *start_time, *end_time);
            return true;
        }
        if(function == "deleteAll") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            delete_all_async(m_profile_world, std::move(promise));
            return true;
        }

        error = "Unknown History function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto dispatch_ev = [&](auto& l) {
            if(command == "add") {
                l.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                l.removeListener(webview, listener, script_world);
                return true;
            }
            return false;
        };
        if(event == "onVisited") return dispatch_ev(onVisited);
        if(event == "onVisitRemoved") return dispatch_ev(onVisitRemoved);
        error = "Unknown History event: " + event;
        return false;
    }

    v2::Listener<rfl::Generic> onVisited;
    v2::Listener<rfl::Generic> onVisitRemoved;

private:
    static rfl::Generic make_history_item(const orion::HistoryEntryDto& e, int visit_count)
    {
        rfl::Generic::Object obj;
        obj["id"] = std::to_string(e.id.value);
        obj["url"] = e.address;
        obj["title"] = e.website;
        obj["lastVisitTime"] = static_cast<double>(e.visited_at.value) * 1000.0;
        obj["visitCount"] = visit_count;
        obj["typedCount"] = 0;
        return rfl::Generic(std::move(obj));
    }

    detached_task search_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        std::string text,
        double start_time_ms,
        std::optional<double> end_time_ms,
        int max_results)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetHistoryEntryIdsQuery q;
        q.profile_id = pid;
        if(start_time_ms > 0.0) {
            q.visited_after = orion::UnixTimeUtc64(static_cast<int64_t>(start_time_ms / 1000.0));
        }
        if(end_time_ms && *end_time_ms > 0.0) {
            q.visited_before = orion::UnixTimeUtc64(static_cast<int64_t>(std::ceil(*end_time_ms / 1000.0)));
        }
        q.search_filter = text;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_history_entries_by_query), q);
        if(profile_world.expired()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }

        struct Agg {
            orion::HistoryEntryDto latest;
            int count = 0;
        };
        std::map<std::string, Agg> by_url;
        std::vector<std::string> order;
        for(const auto& e : reply.entries) {
            auto it = by_url.find(e.address);
            if(it == by_url.end()) {
                by_url[e.address] = {e, 1};
                order.push_back(e.address);
            } else {
                it->second.count++;
                if(e.visited_at.value > it->second.latest.visited_at.value) {
                    it->second.latest = e;
                }
            }
        }

        std::vector<rfl::Generic> out;
        for(const auto& url : order) {
            if(static_cast<int>(out.size()) >= max_results) break;
            const auto& agg = by_url[url];
            out.push_back(make_history_item(agg.latest, agg.count));
        }
        promise.resolve(out);
        co_return;
    }

    detached_task get_visits_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        std::string url)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetHistoryEntryIdsQuery q;
        q.profile_id = pid;
        q.search_filter = url;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_history_entries_by_query), q);
        if(profile_world.expired()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }

        std::vector<rfl::Generic> out;
        for(const auto& e : reply.entries) {
            if(e.address != url) continue;
            rfl::Generic::Object v;
            v["id"] = std::to_string(e.id.value);
            v["visitId"] = std::to_string(e.id.value);
            v["visitTime"] = static_cast<double>(e.visited_at.value) * 1000.0;
            v["referringVisitId"] = std::string("0");
            v["transition"] = std::string("link");
            out.emplace_back(std::move(v));
        }
        promise.resolve(out);
        co_return;
    }

    detached_task add_url_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        std::string url,
        std::string title)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::CreateHistoryEntryQuery q;
        q.profile_id = pid;
        q.visited_at = orion::UnixTimeUtc64(extended_detail::now_epoch_seconds());
        q.address = url;
        q.website = title;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::create_history_entry), q);
        if(profile_world.expired()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }
        promise.resolve();
        co_return;
    }

    detached_task delete_url_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        std::string url)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetHistoryEntryIdsQuery q;
        q.profile_id = pid;
        q.search_filter = url;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_history_entries_by_query), q);
        if(profile_world.expired()) co_return;
        std::vector<orion::HistoryEntryId> ids;
        for(const auto& e : reply.entries) {
            if(e.address == url) ids.push_back(e.id);
        }
        if(!ids.empty()) {
            const auto err = co_await async(
                invoke(api, &orion::CoreApi::delete_history_entries), ids);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            rfl::Generic::Object removed;
            removed["allHistory"] = false;
            rfl::Generic::Array urls;
            urls.emplace_back(url);
            removed["urls"] = std::move(urls);
            onVisitRemoved.notify(rfl::Generic(std::move(removed)));
        }
        promise.resolve();
        co_return;
    }

    detached_task delete_range_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        double start_time_ms,
        double end_time_ms)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetHistoryEntryIdsQuery q;
        q.profile_id = pid;
        q.visited_after = orion::UnixTimeUtc64(static_cast<int64_t>(std::max(0.0, start_time_ms) / 1000.0));
        q.visited_before = orion::UnixTimeUtc64(static_cast<int64_t>(std::ceil(std::max(0.0, end_time_ms) / 1000.0)));
        const auto entries_reply = co_await async(
            invoke(api, &orion::CoreApi::get_history_entries_by_query), q);
        if(profile_world.expired()) co_return;

        std::vector<orion::HistoryEntryId> ids;
        std::set<std::string> urls;
        for(const auto& e : entries_reply.entries) {
            ids.push_back(e.id);
            urls.insert(e.address);
        }
        if(!ids.empty()) {
            const auto err = co_await async(
                invoke(api, &orion::CoreApi::delete_history_entries), ids);
            if(profile_world.expired()) co_return;
            if(err) {
                promise.reject(err.message());
                co_return;
            }
            rfl::Generic::Object removed;
            removed["allHistory"] = false;
            rfl::Generic::Array url_arr;
            for(const auto& u : urls) url_arr.emplace_back(u);
            removed["urls"] = std::move(url_arr);
            onVisitRemoved.notify(rfl::Generic(std::move(removed)));
        }
        promise.resolve();
        co_return;
    }

    detached_task delete_all_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::ProfileHistoryQuery q;
        q.profile_id = pid;
        const auto err = co_await async(
            invoke(api, &orion::CoreApi::clear_history_entries), q);
        if(profile_world.expired()) co_return;
        if(err) {
            promise.reject(err.message());
            co_return;
        }
        rfl::Generic::Object removed;
        removed["allHistory"] = true;
        removed["urls"] = rfl::Generic::Array{};
        onVisitRemoved.notify(rfl::Generic(std::move(removed)));
        promise.resolve();
        co_return;
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::optional<orion::ObserverId> m_history_observer;
};

// ============================================================================
// 3. chrome.downloads / browser.downloads
// ============================================================================

class DownloadsApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void initialize_observers()
    {
        auto world = m_profile_world.lock();
        if(!world || m_downloads_observer) return;
        m_downloads_observer = world->core_api().downloads_change().add_observer(
            [this, profile_world = m_profile_world](const orion::DownloadsChange& change) {
                auto locked = profile_world.lock();
                if(!locked || !locked->runtime()) return;
                const auto pid = locked->runtime()->profile_id();
                const bool incognito = locked->runtime()->private_mode() == orion::PrivateMode::yes;
                for(const auto& d : change.created) {
                    if(d.profile_id != pid) continue;
                    onCreated.notify(make_download_item(d, incognito));
                }
                for(const auto& d : change.updated) {
                    if(d.profile_id != pid) continue;
                    rfl::Generic::Object delta;
                    delta["id"] = static_cast<int>(d.id.value);
                    rfl::Generic::Object state_delta;
                    state_delta["current"] = map_download_state(d.operation_state);
                    delta["state"] = std::move(state_delta);
                    rfl::Generic::Object paused_delta;
                    paused_delta["current"] = (d.operation_state == orion::DownloadOperationState::paused);
                    delta["paused"] = std::move(paused_delta);
                    if(!d.path.empty()) {
                        rfl::Generic::Object fn_delta;
                        fn_delta["current"] = d.path;
                        delta["filename"] = std::move(fn_delta);
                    }
                    onChanged.notify(rfl::Generic(std::move(delta)));
                }
            });
    }

    void cleanup()
    {
        auto world = m_profile_world.lock();
        if(world && m_downloads_observer) {
            world->core_api().downloads_change().remove_observer(*m_downloads_observer);
            m_downloads_observer.reset();
        }
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "download") {
            v2::Promise<int> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object opts;
            if(const auto* v = extra_detail::find_prop(args, "options")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    opts = *obj;
                }
            }
            const auto url = extra_detail::get_string_prop(opts, "url");
            if(!url || url->empty()) {
                promise.reject("downloads.download requires options.url");
                return true;
            }
            const std::optional<std::string> filename = extra_detail::get_string_prop(opts, "filename");
            const bool save_as = extra_detail::get_bool_prop(opts, "saveAs").value_or(false);
            if(!runtime || !runtime->platform_bridge().start_download) {
                promise.reject("downloads.download bridge is unavailable");
                return true;
            }
            runtime->platform_bridge().start_download(
                *url, filename, save_as,
                [promise](std::optional<int64_t> download_id, std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                    } else if(download_id) {
                        promise.resolve(static_cast<int>(*download_id));
                    } else {
                        promise.reject("Failed to start download");
                    }
                });
            return true;
        }
        if(function == "search") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object query;
            if(const auto* v = extra_detail::find_prop(args, "query")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    query = *obj;
                }
            }
            search_async(m_profile_world, std::move(promise), std::move(query));
            return true;
        }
        if(function == "cancel") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extended_detail::get_int64_prop(args, "downloadId");
            if(!id) {
                promise.reject("downloads.cancel requires downloadId");
                return true;
            }
            if(runtime && runtime->platform_bridge().cancel_download) {
                runtime->platform_bridge().cancel_download(*id);
            }
            cancel_db_async(m_profile_world, std::move(promise), *id);
            return true;
        }
        if(function == "open") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extended_detail::get_int64_prop(args, "downloadId");
            if(!id) {
                promise.reject("downloads.open requires downloadId");
                return true;
            }
            if(!runtime || !runtime->platform_bridge().open_download) {
                promise.reject("downloads.open bridge is unavailable");
                return true;
            }
            if(runtime->platform_bridge().open_download(*id)) {
                promise.resolve();
            } else {
                promise.reject("Failed to open download");
            }
            return true;
        }
        if(function == "show") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extended_detail::get_int64_prop(args, "downloadId");
            if(!id) {
                promise.reject("downloads.show requires downloadId");
                return true;
            }
            if(runtime && runtime->platform_bridge().show_download) {
                runtime->platform_bridge().show_download(*id);
            }
            promise.resolve();
            return true;
        }
        if(function == "showDefaultFolder") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            if(runtime && runtime->platform_bridge().show_default_download_folder) {
                runtime->platform_bridge().show_default_download_folder();
            }
            promise.resolve();
            return true;
        }
        if(function == "erase") {
            v2::Promise<std::vector<int>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object query;
            if(const auto* v = extra_detail::find_prop(args, "query")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    query = *obj;
                }
            }
            erase_async(m_profile_world, std::move(promise), std::move(query));
            return true;
        }
        if(function == "removeFile") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extended_detail::get_int64_prop(args, "downloadId");
            if(!id) {
                promise.reject("downloads.removeFile requires downloadId");
                return true;
            }
            remove_file_async(m_profile_world, std::move(promise), *id);
            return true;
        }

        error = "Unknown Downloads function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto dispatch_ev = [&](auto& l) {
            if(command == "add") {
                l.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                l.removeListener(webview, listener, script_world);
                return true;
            }
            return false;
        };
        if(event == "onCreated") return dispatch_ev(onCreated);
        if(event == "onChanged") return dispatch_ev(onChanged);
        error = "Unknown Downloads event: " + event;
        return false;
    }

    v2::Listener<rfl::Generic> onCreated;
    v2::Listener<rfl::Generic> onChanged;

private:
    static std::string map_download_state(orion::DownloadOperationState s)
    {
        switch(s) {
        case orion::DownloadOperationState::finished: return "complete";
        case orion::DownloadOperationState::failed:
        case orion::DownloadOperationState::cancelled:
        case orion::DownloadOperationState::cancelling:
            return "interrupted";
        case orion::DownloadOperationState::downloading:
        case orion::DownloadOperationState::paused:
        default:
            return "in_progress";
        }
    }

    static rfl::Generic make_download_item(const orion::DownloadDto& d, bool incognito)
    {
        std::error_code ec;
        const bool exists = !d.path.empty() && std::filesystem::exists(d.path, ec);
        rfl::Generic::Object obj;
        obj["id"] = static_cast<int>(d.id.value);
        obj["url"] = d.origin_uri;
        obj["finalUrl"] = d.origin_uri;
        obj["filename"] = d.path.empty() ? d.name : d.path;
        obj["incognito"] = incognito;
        obj["danger"] = std::string("safe");
        obj["mime"] = std::string("application/octet-stream");
        obj["startTime"] = extended_detail::unix_seconds_to_iso8601(d.timestamp.value);
        obj["state"] = map_download_state(d.operation_state);
        obj["paused"] = (d.operation_state == orion::DownloadOperationState::paused);
        obj["canResume"] = (d.operation_state == orion::DownloadOperationState::paused);
        obj["bytesReceived"] = static_cast<double>(d.current_size);
        obj["totalBytes"] = static_cast<double>(d.total_size);
        obj["fileSize"] = static_cast<double>(d.total_size);
        obj["exists"] = exists;
        return rfl::Generic(std::move(obj));
    }

    static bool matches_download_query(const orion::DownloadDto& d, const rfl::Generic::Object& query)
    {
        if(auto id = extended_detail::get_int64_prop(query, "id")) {
            if(d.id.value != *id) return false;
        }
        if(auto url = extra_detail::get_string_prop(query, "url")) {
            if(d.origin_uri != *url) return false;
        }
        if(auto fn = extra_detail::get_string_prop(query, "filename")) {
            const std::string effective = d.path.empty() ? d.name : d.path;
            if(effective != *fn) return false;
        }
        if(auto state = extra_detail::get_string_prop(query, "state")) {
            if(map_download_state(d.operation_state) != *state) return false;
        }
        if(auto exists_req = extra_detail::get_bool_prop(query, "exists")) {
            std::error_code ec;
            const bool exists = !d.path.empty() && std::filesystem::exists(d.path, ec);
            if(exists != *exists_req) return false;
        }
        const auto terms = extra_detail::get_string_array_prop(query, "query");
        for(const auto& term : terms) {
            if(!extended_detail::contains_ci(d.origin_uri, term)
                && !extended_detail::contains_ci(d.path, term)
                && !extended_detail::contains_ci(d.name, term)) {
                return false;
            }
        }
        return true;
    }

    detached_task search_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        rfl::Generic::Object query)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
        auto* api = &world->core_api();
        world.reset();

        orion::GetDownloadIdsQuery q;
        q.profile_id = pid;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_downloads_by_query), q);
        if(profile_world.expired()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }

        const int limit = extra_detail::get_int_prop(query, "limit").value_or(1000);
        std::vector<rfl::Generic> out;
        for(const auto& d : reply.downloads) {
            if(!matches_download_query(d, query)) continue;
            out.push_back(make_download_item(d, incognito));
            if(limit > 0 && static_cast<int>(out.size()) >= limit) break;
        }
        promise.resolve(out);
        co_return;
    }

    detached_task cancel_db_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        int64_t download_id)
    {
        auto world = profile_world.lock();
        if(!world) {
            promise.resolve();
            co_return;
        }
        auto* api = &world->core_api();
        world.reset();

        orion::UpdateDownloadQuery uq{};
        uq.id = orion::DownloadId(download_id);
        uq.update_operation_state = true;
        uq.operation_state = orion::DownloadOperationState::cancelled;
        co_await async(
            invoke(api, &orion::CoreApi::update_downloads),
            std::vector<orion::UpdateDownloadQuery>{uq});
        if(profile_world.expired()) co_return;
        promise.resolve();
        co_return;
    }

    detached_task erase_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<int>> promise,
        rfl::Generic::Object query)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetDownloadIdsQuery gq;
        gq.profile_id = pid;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_downloads_by_query), gq);
        if(profile_world.expired()) co_return;

        std::vector<orion::DownloadId> ids_to_delete;
        std::vector<int> erased_ids;
        for(const auto& d : reply.downloads) {
            if(!matches_download_query(d, query)) continue;
            ids_to_delete.push_back(d.id);
            erased_ids.push_back(static_cast<int>(d.id.value));
        }
        if(!ids_to_delete.empty()) {
            orion::DeleteDownloadsQuery dq;
            dq.profile_id = pid;
            dq.ids = ids_to_delete;
            const auto del_reply = co_await async(
                invoke(api, &orion::CoreApi::delete_downloads), dq);
            if(profile_world.expired()) co_return;
            if(del_reply.err) {
                promise.reject(del_reply.err.message());
                co_return;
            }
        }
        promise.resolve(erased_ids);
        co_return;
    }

    detached_task remove_file_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        int64_t download_id)
    {
        auto world = profile_world.lock();
        if(!world) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        auto* api = &world->core_api();
        world.reset();

        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_downloads),
            std::vector<orion::DownloadId>{orion::DownloadId(download_id)});
        if(profile_world.expired()) co_return;
        if(reply.downloads.empty()) {
            promise.reject("Download not found");
            co_return;
        }
        const std::string& path = reply.downloads.front().path;
        if(!path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            if(ec) {
                promise.reject("Failed to remove downloaded file: " + ec.message());
                co_return;
            }
        }
        promise.resolve();
        co_return;
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::optional<orion::ObserverId> m_downloads_observer;
};

// ============================================================================
// 4. chrome.sidePanel + browser.sidebarAction
// ============================================================================

class SidePanelApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void load_extension(const WebExtension& extension)
    {
        const std::string ext_id = extension.extension_id().value;
        PanelState state;
        state.default_title = extension.default_title().value_or(ext_id);

        if(auto manifest_data = extension.resources().data_for_path("manifest.json")) {
            const std::string json = strip_utf8_bom(std::string_view(
                reinterpret_cast<const char*>(manifest_data->data), manifest_data->datalen));
            if(auto parsed = rfl::json::read<rfl::Generic>(json)) {
                if(const auto* root = std::get_if<rfl::Generic::Object>(&parsed->get())) {
                    if(const auto* sp = extra_detail::find_prop(*root, "side_panel")) {
                        if(const auto* obj = std::get_if<rfl::Generic::Object>(&sp->get())) {
                            if(auto p = extra_detail::get_string_prop(*obj, "default_path")) {
                                state.default_path = *p;
                            }
                        }
                    }
                    if(const auto* sa = extra_detail::find_prop(*root, "sidebar_action")) {
                        if(const auto* obj = std::get_if<rfl::Generic::Object>(&sa->get())) {
                            if(auto p = extra_detail::get_string_prop(*obj, "default_panel")) {
                                if(state.default_path.empty()) state.default_path = *p;
                            }
                            if(auto t = extra_detail::get_string_prop(*obj, "default_title")) {
                                state.default_title = extension.resources().localize_string(*t);
                            }
                        }
                    }
                }
            }
        }

        state.global.path = state.default_path;
        state.global.title = state.default_title;
        state.global.enabled = true;
        m_states[ext_id] = std::move(state);
    }

    void clear_extension(const std::string& extension_id)
    {
        if(auto it = m_states.find(extension_id); it != m_states.end() && it->second.is_open) {
            if(auto world = m_profile_world.lock()) {
                if(auto* rt = world->runtime(); rt && rt->platform_bridge().close_side_panel) {
                    rt->platform_bridge().close_side_panel(extension_id);
                }
            }
        }
        m_states.erase(extension_id);
    }

    void clear_all()
    {
        std::vector<std::string> open_ids;
        for(const auto& [ext_id, st] : m_states) {
            if(st.is_open) open_ids.push_back(ext_id);
        }
        m_states.clear();
        if(auto world = m_profile_world.lock()) {
            if(auto* rt = world->runtime(); rt && rt->platform_bridge().close_side_panel) {
                for(const auto& ext_id : open_ids) {
                    rt->platform_bridge().close_side_panel(ext_id);
                }
            }
        }
    }

    bool open_panel_on_action_click(const std::string& extension_id) const
    {
        auto it = m_states.find(extension_id);
        return it != m_states.end() && it->second.open_panel_on_action_click;
    }

    std::optional<std::string> effective_sidebar_uri(
        const std::string& extension_id,
        std::optional<int64_t> tab_id = std::nullopt) const
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        auto ext = runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
        if(!ext) return std::nullopt;

        const std::string path = resolve_path(extension_id, tab_id);
        if(path.empty()) return ext->default_sidebar_uri();
        return extended_detail::make_extension_uri(*ext, path);
    }

    void trigger_open(
        const std::string& extension_id,
        std::optional<int64_t> tab_id,
        std::function<void(std::optional<std::string>)> completion = nullptr)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        auto ext = runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
        if(!runtime || !ext) {
            if(completion) completion("Extension is not loaded");
            return;
        }
        auto& state = m_states[extension_id];
        if(!resolve_enabled(extension_id, tab_id)) {
            if(completion) completion("Side panel is disabled for this tab");
            return;
        }
        const auto uri = effective_sidebar_uri(extension_id, tab_id);
        if(!uri || uri->empty()) {
            if(completion) completion("No side panel path configured");
            return;
        }
        const std::string title = resolve_title(extension_id, tab_id, *ext);
        if(!runtime->platform_bridge().open_side_panel) {
            if(completion) completion("sidePanel.open bridge is unavailable");
            return;
        }
        auto profile_world = m_profile_world;
        runtime->platform_bridge().open_side_panel(
            extension_id, title, *uri, tab_id,
            [this, profile_world, extension_id, completion = std::move(completion)](
                std::optional<std::string> err) mutable {
                if(!err && !profile_world.expired()) {
                    m_states[extension_id].is_open = true;
                }
                if(completion) completion(std::move(err));
            });
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);
        auto& state = m_states[extension_id];

        if(function == "setOptions") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object opts;
            if(const auto* v = extra_detail::find_prop(args, "options")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    opts = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(opts, "tabId");
            PanelOptions& target = tab_id ? state.per_tab[*tab_id] : state.global;
            if(auto p = extra_detail::get_string_prop(opts, "path")) {
                target.path = *p;
            }
            if(auto e = extra_detail::get_bool_prop(opts, "enabled")) {
                target.enabled = *e;
            }
            promise.resolve();
            return true;
        }
        if(function == "getOptions") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object opts;
            if(const auto* v = extra_detail::find_prop(args, "options")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    opts = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(opts, "tabId");
            rfl::Generic::Object res;
            if(tab_id) res["tabId"] = static_cast<int>(*tab_id);
            const std::string path = resolve_path(extension_id, tab_id);
            if(!path.empty()) res["path"] = path;
            res["enabled"] = resolve_enabled(extension_id, tab_id);
            promise.resolve(rfl::Generic(std::move(res)));
            return true;
        }
        if(function == "setPanelBehavior") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object behavior;
            if(const auto* v = extra_detail::find_prop(args, "behavior")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    behavior = *obj;
                }
            }
            if(auto v = extra_detail::get_bool_prop(behavior, "openPanelOnActionClick")) {
                state.open_panel_on_action_click = *v;
            }
            promise.resolve();
            return true;
        }
        if(function == "getPanelBehavior") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object res;
            res["openPanelOnActionClick"] = state.open_panel_on_action_click;
            promise.resolve(rfl::Generic(std::move(res)));
            return true;
        }
        if(function == "open") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object opts;
            if(const auto* v = extra_detail::find_prop(args, "options")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    opts = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(opts, "tabId");
            trigger_open(extension_id, tab_id, [promise](std::optional<std::string> err) mutable {
                if(err) promise.reject(*err);
                else promise.resolve();
            });
            return true;
        }
        if(function == "close") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            state.is_open = false;
            if(runtime && runtime->platform_bridge().close_side_panel) {
                runtime->platform_bridge().close_side_panel(extension_id);
            }
            promise.resolve();
            return true;
        }
        if(function == "toggle") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            if(state.is_open) {
                state.is_open = false;
                if(runtime && runtime->platform_bridge().close_side_panel) {
                    runtime->platform_bridge().close_side_panel(extension_id);
                }
                promise.resolve();
            } else {
                trigger_open(extension_id, std::nullopt, [promise](std::optional<std::string> err) mutable {
                    if(err) promise.reject(*err);
                    else promise.resolve();
                });
            }
            return true;
        }
        if(function == "setPanel") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(details, "tabId");
            const auto panel = extra_detail::get_string_prop(details, "panel");
            PanelOptions& target = tab_id ? state.per_tab[*tab_id] : state.global;
            if(panel && !panel->empty()) {
                target.path = *panel;
            } else {
                target.path = state.default_path;
            }
            promise.resolve();
            return true;
        }
        if(function == "getPanel") {
            v2::Promise<std::string> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(details, "tabId");
            promise.resolve(effective_sidebar_uri(extension_id, tab_id).value_or(""));
            return true;
        }
        if(function == "setTitle") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(details, "tabId");
            const auto title = extra_detail::get_string_prop(details, "title");
            PanelOptions& target = tab_id ? state.per_tab[*tab_id] : state.global;
            target.title = (title && !title->empty()) ? *title : state.default_title;
            promise.resolve();
            return true;
        }
        if(function == "getTitle") {
            v2::Promise<std::string> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto tab_id = extended_detail::get_int64_prop(details, "tabId");
            auto ext = runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
            if(!ext) {
                promise.resolve(state.default_title);
                return true;
            }
            promise.resolve(resolve_title(extension_id, tab_id, *ext));
            return true;
        }
        if(function == "setIcon") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            promise.resolve();
            return true;
        }
        if(function == "isOpen") {
            v2::Promise<bool> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            promise.resolve(state.is_open);
            return true;
        }

        error = "Unknown SidePanel function: " + function;
        return false;
    }

    bool handle_event(
        int, const std::string& event, const std::string&, const std::string&,
        orion::bridge::WebViewBridge&, const std::string&, const std::string&,
        v2::SecurityProfile, std::string& error)
    {
        error = "Unknown SidePanel event: " + event;
        return false;
    }

private:
    struct PanelOptions {
        std::optional<std::string> path;
        std::optional<std::string> title;
        std::optional<bool> enabled;
    };

    struct PanelState {
        std::string default_path;
        std::string default_title;
        PanelOptions global;
        std::map<int64_t, PanelOptions> per_tab;
        bool open_panel_on_action_click = false;
        bool is_open = false;
    };

    std::string resolve_path(const std::string& extension_id, std::optional<int64_t> tab_id) const
    {
        auto it = m_states.find(extension_id);
        if(it == m_states.end()) return {};
        if(tab_id) {
            if(auto tit = it->second.per_tab.find(*tab_id); tit != it->second.per_tab.end() && tit->second.path) {
                return *tit->second.path;
            }
        }
        if(it->second.global.path) return *it->second.global.path;
        return it->second.default_path;
    }

    bool resolve_enabled(const std::string& extension_id, std::optional<int64_t> tab_id) const
    {
        auto it = m_states.find(extension_id);
        if(it == m_states.end()) return true;
        if(tab_id) {
            if(auto tit = it->second.per_tab.find(*tab_id); tit != it->second.per_tab.end() && tit->second.enabled) {
                return *tit->second.enabled;
            }
        }
        return it->second.global.enabled.value_or(true);
    }

    std::string resolve_title(
        const std::string& extension_id,
        std::optional<int64_t> tab_id,
        const WebExtension& ext) const
    {
        auto it = m_states.find(extension_id);
        if(it != m_states.end()) {
            if(tab_id) {
                if(auto tit = it->second.per_tab.find(*tab_id); tit != it->second.per_tab.end() && tit->second.title) {
                    return *tit->second.title;
                }
            }
            if(it->second.global.title && !it->second.global.title->empty()) {
                return *it->second.global.title;
            }
            if(!it->second.default_title.empty()) {
                return it->second.default_title;
            }
        }
        return ext.default_title().value_or(extension_id);
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, PanelState> m_states;
};

// ============================================================================
// 5. chrome.offscreen
// ============================================================================

class OffscreenApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void clear_extension(const std::string& extension_id)
    {
        if(m_active_extensions.erase(extension_id) > 0) {
            if(auto world = m_profile_world.lock()) {
                if(auto* rt = world->runtime(); rt && rt->platform_bridge().close_offscreen_document) {
                    rt->platform_bridge().close_offscreen_document(extension_id, nullptr);
                }
            }
        }
    }

    void clear_all()
    {
        std::vector<std::string> ids(m_active_extensions.begin(), m_active_extensions.end());
        m_active_extensions.clear();
        if(auto world = m_profile_world.lock()) {
            if(auto* rt = world->runtime(); rt && rt->platform_bridge().close_offscreen_document) {
                for(const auto& id : ids) {
                    rt->platform_bridge().close_offscreen_document(id, nullptr);
                }
            }
        }
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "createDocument") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object params;
            if(const auto* v = extra_detail::find_prop(args, "parameters")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    params = *obj;
                }
            }
            const auto url = extra_detail::get_string_prop(params, "url");
            const auto reasons = extra_detail::get_string_array_prop(params, "reasons");
            const auto justification = extra_detail::get_string_prop(params, "justification");
            if(!url || url->empty()) {
                promise.reject("offscreen.createDocument requires url");
                return true;
            }
            if(reasons.empty()) {
                promise.reject("offscreen.createDocument requires at least one reason");
                return true;
            }
            if(!justification || justification->empty()) {
                promise.reject("offscreen.createDocument requires justification");
                return true;
            }
            auto ext = runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
            if(!runtime || !ext) {
                promise.reject("Extension is not loaded");
                return true;
            }
            const std::string resolved_uri = extended_detail::make_extension_uri(*ext, *url);
            const std::string expected_prefix =
                ext->resources().scheme() + "://" + ext->extension_id().value + "/";
            if(!resolved_uri.starts_with(expected_prefix)) {
                promise.reject("Offscreen document URL must belong to the extension origin");
                return true;
            }
            if(runtime->platform_bridge().has_offscreen_document
                && runtime->platform_bridge().has_offscreen_document(extension_id)) {
                promise.reject("Only a single offscreen document may be created.");
                return true;
            }
            if(!runtime->platform_bridge().create_offscreen_document) {
                promise.reject("offscreen.createDocument bridge is unavailable");
                return true;
            }
            auto profile_world = m_profile_world;
            runtime->platform_bridge().create_offscreen_document(
                extension_id, resolved_uri, reasons, *justification,
                [this, profile_world, extension_id, promise](std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                    } else {
                        if(!profile_world.expired()) {
                            m_active_extensions.insert(extension_id);
                        }
                        promise.resolve();
                    }
                });
            return true;
        }
        if(function == "closeDocument") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            if(!runtime || !runtime->platform_bridge().close_offscreen_document) {
                m_active_extensions.erase(extension_id);
                promise.resolve();
                return true;
            }
            auto profile_world = m_profile_world;
            runtime->platform_bridge().close_offscreen_document(
                extension_id,
                [this, profile_world, extension_id, promise](std::optional<std::string> err) mutable {
                    if(!profile_world.expired()) {
                        m_active_extensions.erase(extension_id);
                    }
                    if(err) promise.reject(*err);
                    else promise.resolve();
                });
            return true;
        }
        if(function == "hasDocument") {
            v2::Promise<bool> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            bool has_doc = false;
            if(runtime && runtime->platform_bridge().has_offscreen_document) {
                has_doc = runtime->platform_bridge().has_offscreen_document(extension_id);
            } else {
                has_doc = m_active_extensions.contains(extension_id);
            }
            promise.resolve(has_doc);
            return true;
        }

        error = "Unknown Offscreen function: " + function;
        return false;
    }

    bool handle_event(
        int, const std::string& event, const std::string&, const std::string&,
        orion::bridge::WebViewBridge&, const std::string&, const std::string&,
        v2::SecurityProfile, std::string& error)
    {
        error = "Unknown Offscreen event: " + event;
        return false;
    }

private:
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::set<std::string> m_active_extensions;
};

// ============================================================================
// 6. chrome.userScripts
// ============================================================================

class UserScriptsApiImpl {
public:
    struct RegisteredUserScript {
        std::string id;
        std::vector<std::string> matches;
        std::vector<std::string> exclude_matches;
        std::vector<std::pair<bool, std::string>> js_items; // (is_file, path_or_code)
        std::string run_at = "document_idle";
        bool all_frames = false;
        std::string world = "USER_SCRIPT";
        std::string world_id;
    };

    struct WorldConfig {
        std::optional<std::string> csp;
        bool messaging = false;
    };

    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void clear_extension(const std::string& extension_id)
    {
        m_scripts.erase(extension_id);
        m_worlds.erase(extension_id);
    }

    void clear_all()
    {
        m_scripts.clear();
        m_worlds.clear();
    }

    std::vector<RegisteredUserScript> registered_scripts_for_extension(
        const std::string& extension_id) const
    {
        std::vector<RegisteredUserScript> out;
        auto it = m_scripts.find(extension_id);
        if(it == m_scripts.end()) return out;
        for(const auto& [id, script] : it->second) {
            out.push_back(script);
        }
        return out;
    }

    static std::string compile_user_script_source(
        const WebExtension& extension,
        const RegisteredUserScript& script)
    {
        std::string combined;
        for(const auto& [is_file, val] : script.js_items) {
            if(is_file) {
                if(auto data = extension.resources().data_for_path(val)) {
                    combined += strip_utf8_bom(std::string_view(
                        reinterpret_cast<const char*>(data->data), data->datalen));
                    combined += "\n";
                }
            } else {
                combined += val;
                combined += "\n";
            }
        }
        return combined;
    }

    static std::string script_world_name(
        const std::string& extension_id,
        const RegisteredUserScript& script)
    {
        if(script.world == "MAIN") {
            return {};
        }
        std::string name = "WebExtensionUserScript:" + extension_id;
        if(!script.world_id.empty()) {
            name += ":" + script.world_id;
        }
        return name;
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        auto ext = runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "register") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            if(!runtime || !ext) {
                promise.reject("Extension is not loaded");
                return true;
            }
            const auto* scripts_val = extra_detail::find_prop(args, "scripts");
            const auto* scripts_arr = scripts_val
                ? std::get_if<rfl::Generic::Array>(&scripts_val->get())
                : nullptr;
            if(!scripts_arr) {
                promise.reject("userScripts.register requires an array of scripts");
                return true;
            }
            auto& ext_scripts = m_scripts[extension_id];
            std::vector<RegisteredUserScript> parsed_scripts;
            for(const auto& item : *scripts_arr) {
                const auto* obj = std::get_if<rfl::Generic::Object>(&item.get());
                if(!obj) {
                    promise.reject("Invalid user script object");
                    return true;
                }
                std::string parse_err;
                auto parsed = parse_script(*obj, parse_err);
                if(!parsed) {
                    promise.reject(parse_err);
                    return true;
                }
                if(ext_scripts.contains(parsed->id)) {
                    promise.reject("Duplicate user script ID: " + parsed->id);
                    return true;
                }
                parsed_scripts.push_back(std::move(*parsed));
            }
            for(auto& script : parsed_scripts) {
                inject_live(*runtime, *ext, script);
                const std::string id = script.id;
                ext_scripts[id] = std::move(script);
            }
            promise.resolve();
            return true;
        }
        if(function == "getScripts") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            std::set<std::string> filter_ids;
            if(const auto* f = extra_detail::find_prop(args, "filter")) {
                if(const auto* fobj = std::get_if<rfl::Generic::Object>(&f->get())) {
                    for(const auto& id : extra_detail::get_string_array_prop(*fobj, "ids")) {
                        filter_ids.insert(id);
                    }
                }
            }
            std::vector<rfl::Generic> out;
            if(auto it = m_scripts.find(extension_id); it != m_scripts.end()) {
                for(const auto& [id, s] : it->second) {
                    if(!filter_ids.empty() && !filter_ids.contains(id)) continue;
                    out.push_back(to_generic(s));
                }
            }
            promise.resolve(out);
            return true;
        }
        if(function == "update") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            if(!runtime || !ext) {
                promise.reject("Extension is not loaded");
                return true;
            }
            const auto* scripts_val = extra_detail::find_prop(args, "scripts");
            const auto* scripts_arr = scripts_val
                ? std::get_if<rfl::Generic::Array>(&scripts_val->get())
                : nullptr;
            if(!scripts_arr) {
                promise.reject("userScripts.update requires an array of scripts");
                return true;
            }
            auto& ext_scripts = m_scripts[extension_id];
            for(const auto& item : *scripts_arr) {
                const auto* obj = std::get_if<rfl::Generic::Object>(&item.get());
                if(!obj) continue;
                const auto id = extra_detail::get_string_prop(*obj, "id");
                if(!id || !ext_scripts.contains(*id)) {
                    promise.reject("User script not found for update: " + id.value_or(""));
                    return true;
                }
                auto& existing = ext_scripts[*id];
                if(extra_detail::find_prop(*obj, "matches")) {
                    existing.matches = extra_detail::get_string_array_prop(*obj, "matches");
                }
                if(extra_detail::find_prop(*obj, "excludeMatches")) {
                    existing.exclude_matches = extra_detail::get_string_array_prop(*obj, "excludeMatches");
                }
                if(extra_detail::find_prop(*obj, "js")) {
                    existing.js_items = parse_js_items(*obj);
                }
                if(auto ra = extra_detail::get_string_prop(*obj, "runAt")) existing.run_at = *ra;
                if(auto af = extra_detail::get_bool_prop(*obj, "allFrames")) existing.all_frames = *af;
                if(auto w = extra_detail::get_string_prop(*obj, "world")) existing.world = *w;
                if(auto wid = extra_detail::get_string_prop(*obj, "worldId")) existing.world_id = *wid;
                inject_live(*runtime, *ext, existing);
            }
            promise.resolve();
            return true;
        }
        if(function == "unregister") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            auto ext_it = m_scripts.find(extension_id);
            if(ext_it == m_scripts.end()) {
                promise.resolve();
                return true;
            }
            std::vector<std::string> ids;
            bool has_ids_filter = false;
            if(const auto* f = extra_detail::find_prop(args, "filter")) {
                if(const auto* fobj = std::get_if<rfl::Generic::Object>(&f->get())) {
                    if(extra_detail::find_prop(*fobj, "ids")) {
                        has_ids_filter = true;
                        ids = extra_detail::get_string_array_prop(*fobj, "ids");
                    }
                }
            }
            if(!has_ids_filter) {
                ext_it->second.clear();
            } else {
                for(const auto& id : ids) {
                    ext_it->second.erase(id);
                }
            }
            promise.resolve();
            return true;
        }
        if(function == "configureWorld") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object props;
            if(const auto* v = extra_detail::find_prop(args, "properties")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    props = *obj;
                }
            }
            const std::string wid = extra_detail::get_string_prop(props, "worldId").value_or("");
            WorldConfig cfg;
            cfg.csp = extra_detail::get_string_prop(props, "csp");
            cfg.messaging = extra_detail::get_bool_prop(props, "messaging").value_or(false);
            m_worlds[extension_id][wid] = std::move(cfg);
            promise.resolve();
            return true;
        }

        error = "Unknown UserScripts function: " + function;
        return false;
    }

    bool handle_event(
        int, const std::string& event, const std::string&, const std::string&,
        orion::bridge::WebViewBridge&, const std::string&, const std::string&,
        v2::SecurityProfile, std::string& error)
    {
        error = "Unknown UserScripts event: " + event;
        return false;
    }

private:
    static std::vector<std::pair<bool, std::string>> parse_js_items(const rfl::Generic::Object& obj)
    {
        std::vector<std::pair<bool, std::string>> out;
        const auto* v = extra_detail::find_prop(obj, "js");
        if(!v) return out;
        const auto* arr = std::get_if<rfl::Generic::Array>(&v->get());
        if(!arr) return out;
        for(const auto& item : *arr) {
            const auto* js_obj = std::get_if<rfl::Generic::Object>(&item.get());
            if(!js_obj) continue;
            if(auto file = extra_detail::get_string_prop(*js_obj, "file"); file && !file->empty()) {
                out.emplace_back(true, *file);
            } else if(auto code = extra_detail::get_string_prop(*js_obj, "code")) {
                out.emplace_back(false, *code);
            }
        }
        return out;
    }

    static std::optional<RegisteredUserScript> parse_script(
        const rfl::Generic::Object& obj, std::string& err)
    {
        const auto id = extra_detail::get_string_prop(obj, "id");
        if(!id || id->empty() || id->front() == '_') {
            err = "User script must specify a valid non-empty id not starting with '_'";
            return std::nullopt;
        }
        RegisteredUserScript s;
        s.id = *id;
        s.matches = extra_detail::get_string_array_prop(obj, "matches");
        if(s.matches.empty()) {
            err = "User script '" + s.id + "' must specify non-empty matches";
            return std::nullopt;
        }
        s.exclude_matches = extra_detail::get_string_array_prop(obj, "excludeMatches");
        s.js_items = parse_js_items(obj);
        if(s.js_items.empty()) {
            err = "User script '" + s.id + "' must specify non-empty js";
            return std::nullopt;
        }
        s.run_at = extra_detail::get_string_prop(obj, "runAt").value_or("document_idle");
        s.all_frames = extra_detail::get_bool_prop(obj, "allFrames").value_or(false);
        s.world = extra_detail::get_string_prop(obj, "world").value_or("USER_SCRIPT");
        s.world_id = extra_detail::get_string_prop(obj, "worldId").value_or("");
        return s;
    }

    static rfl::Generic to_generic(const RegisteredUserScript& s)
    {
        rfl::Generic::Object obj;
        obj["id"] = s.id;
        rfl::Generic::Array m_arr;
        for(const auto& m : s.matches) m_arr.emplace_back(m);
        obj["matches"] = std::move(m_arr);
        if(!s.exclude_matches.empty()) {
            rfl::Generic::Array ex_arr;
            for(const auto& m : s.exclude_matches) ex_arr.emplace_back(m);
            obj["excludeMatches"] = std::move(ex_arr);
        }
        rfl::Generic::Array js_arr;
        for(const auto& [is_file, val] : s.js_items) {
            rfl::Generic::Object item;
            if(is_file) item["file"] = val;
            else item["code"] = val;
            js_arr.emplace_back(std::move(item));
        }
        obj["js"] = std::move(js_arr);
        obj["runAt"] = s.run_at;
        obj["allFrames"] = s.all_frames;
        obj["world"] = s.world;
        if(!s.world_id.empty()) obj["worldId"] = s.world_id;
        return rfl::Generic(std::move(obj));
    }

    static void inject_live(
        WebExtensionsRuntime& runtime,
        const WebExtension& extension,
        const RegisteredUserScript& script)
    {
        if(!runtime.platform_bridge().add_user_script_to_all_views) {
            return;
        }
        const std::string code = compile_user_script_source(extension, script);
        if(code.empty()) return;
        const auto matches = extended_detail::expand_match_patterns(script.matches);
        const auto exclude_matches = extended_detail::expand_match_patterns(script.exclude_matches);
        const std::string world_name = script_world_name(extension.extension_id().value, script);
        const bool document_start = (script.run_at == "document_start");
        runtime.platform_bridge().add_user_script_to_all_views(
            matches, exclude_matches, code, world_name, document_start, script.all_frames);
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, std::map<std::string, RegisteredUserScript>> m_scripts;
    std::map<std::string, std::map<std::string, WorldConfig>> m_worlds;
};

// ============================================================================
// 7. chrome.management
// ============================================================================

class ManagementApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "getSelf") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            get_one_async(m_profile_world, std::move(promise), extension_id);
            return true;
        }
        if(function == "getAll") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            get_all_async(m_profile_world, std::move(promise));
            return true;
        }
        if(function == "get") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extra_detail::get_string_prop(args, "id");
            if(!id || id->empty()) {
                promise.reject("management.get requires id");
                return true;
            }
            get_one_async(m_profile_world, std::move(promise), *id);
            return true;
        }
        if(function == "setEnabled") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extra_detail::get_string_prop(args, "id");
            const auto enabled = extra_detail::get_bool_prop(args, "enabled");
            if(!id || id->empty() || !enabled) {
                promise.reject("management.setEnabled requires id and enabled");
                return true;
            }
            set_enabled_async(m_profile_world, std::move(promise), *id, *enabled);
            return true;
        }
        if(function == "uninstallSelf") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            uninstall_async(m_profile_world, std::move(promise), extension_id);
            return true;
        }
        if(function == "getPermissionWarningsById") {
            v2::Promise<std::vector<std::string>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto id = extra_detail::get_string_prop(args, "id");
            if(!id || id->empty()) {
                promise.reject("management.getPermissionWarningsById requires id");
                return true;
            }
            auto world = m_profile_world.lock();
            auto* runtime = world ? world->runtime() : nullptr;
            auto ext = runtime ? runtime->extension_for_id(orion::ExtensionId(*id)) : nullptr;
            if(!ext) {
                promise.resolve(std::vector<std::string>{});
                return true;
            }
            promise.resolve(permission_warnings_for(*ext));
            return true;
        }

        error = "Unknown Management function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto dispatch_ev = [&](auto& l) {
            if(command == "add") {
                l.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                l.removeListener(webview, listener, script_world);
                return true;
            }
            return false;
        };
        if(event == "onInstalled") return dispatch_ev(onInstalled);
        if(event == "onUninstalled") return dispatch_ev(onUninstalled);
        if(event == "onEnabled") return dispatch_ev(onEnabled);
        if(event == "onDisabled") return dispatch_ev(onDisabled);
        error = "Unknown Management event: " + event;
        return false;
    }

    v2::Listener<rfl::Generic> onInstalled;
    v2::Listener<std::string> onUninstalled;
    v2::Listener<rfl::Generic> onEnabled;
    v2::Listener<rfl::Generic> onDisabled;

private:
    static std::vector<std::string> permission_warnings_for(const WebExtension& ext)
    {
        std::vector<std::string> warnings;
        std::set<std::string> seen;
        auto add = [&](const std::string& w) {
            if(seen.insert(w).second) warnings.push_back(w);
        };
        for(const auto& p : ext.permissions()) {
            if(p == "bookmarks") add("Read and change your bookmarks");
            else if(p == "history") add("Read and change your browsing history");
            else if(p == "downloads") add("Manage your downloads");
            else if(p == "tabs") add("Read your browsing history");
            else if(p == "cookies") add("Read and change your cookies");
            else if(p == "management") add("Manage your apps, extensions, and themes");
            else if(p == "privacy") add("Change your privacy-related settings");
            else if(p == "proxy") add("Control your proxy settings");
            else if(p == "clipboardRead") add("Read data you copy and paste");
            else if(p == "clipboardWrite") add("Modify data you copy and paste");
            else if(p == "webNavigation") add("Read your browsing history");
            else if(p == "<all_urls>" || p == "*://*/*") add("Read and change all your data on all websites");
            else if(p.find("://") != std::string::npos) add("Read and change your data on " + p);
        }
        if(const auto& hosts = ext.resources().manifest().host_permissions) {
            for(const auto& h : *hosts) {
                if(h == "<all_urls>" || h == "*://*/*") add("Read and change all your data on all websites");
                else add("Read and change your data on " + h);
            }
        }
        return warnings;
    }

    static rfl::Generic build_extension_info(
        const orion::ExtensionDto& dto,
        const WebExtension* loaded_ext)
    {
        rfl::Generic::Object obj;
        obj["id"] = dto.id.value;
        obj["name"] = loaded_ext ? loaded_ext->default_title().value_or(dto.name) : dto.name;
        obj["shortName"] = dto.name;
        obj["description"] = dto.description;
        obj["version"] = dto.version;
        obj["enabled"] = dto.is_enabled;
        obj["mayDisable"] = true;
        obj["installType"] = std::string("normal");
        obj["type"] = std::string("extension");
        obj["isApp"] = false;
        obj["offlineEnabled"] = false;
        obj["optionsUrl"] = std::string();
        obj["homepageUrl"] = std::string();

        rfl::Generic::Array perms;
        rfl::Generic::Array host_perms;
        if(loaded_ext) {
            for(const auto& p : loaded_ext->permissions()) {
                if(p == "<all_urls>" || p.find("://") != std::string::npos) {
                    host_perms.emplace_back(p);
                } else {
                    perms.emplace_back(p);
                }
            }
            if(const auto& hp = loaded_ext->resources().manifest().host_permissions) {
                for(const auto& h : *hp) host_perms.emplace_back(h);
            }
            if(auto opt = loaded_ext->resources().manifest().options_page; opt && !opt->empty()) {
                obj["optionsUrl"] = extended_detail::make_extension_uri(*loaded_ext, *opt);
            } else if(const auto& ui = loaded_ext->resources().manifest().options_ui; ui && ui->page) {
                obj["optionsUrl"] = extended_detail::make_extension_uri(*loaded_ext, *ui->page);
            }
        }
        obj["permissions"] = std::move(perms);
        obj["hostPermissions"] = std::move(host_perms);
        return rfl::Generic(std::move(obj));
    }

    detached_task get_one_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        std::string target_id)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        auto* api = &world->core_api();
        world.reset();

        orion::GetInstalledExtensionsQuery q;
        q.ids = {orion::ExtensionId(target_id)};
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_installed_extensions), q);
        world = profile_world.lock();
        if(!world || !world->runtime()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }
        if(reply.extensions.empty()) {
            promise.reject("Failed to find extension with id " + target_id);
            co_return;
        }
        auto loaded = world->runtime()->extension_for_id(orion::ExtensionId(target_id));
        promise.resolve(build_extension_info(reply.extensions.front(), loaded.get()));
        co_return;
    }

    detached_task get_all_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetInstalledExtensionIdsQuery iq;
        iq.profile_id = pid;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::get_installed_extensions_by_query), iq);
        world = profile_world.lock();
        if(!world || !world->runtime()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }

        std::vector<rfl::Generic> out;
        for(const auto& dto : reply.extensions) {
            auto loaded = world->runtime()->extension_for_id(dto.id);
            out.push_back(build_extension_info(dto, loaded.get()));
        }
        promise.resolve(out);
        co_return;
    }

    detached_task set_enabled_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        std::string target_id,
        bool enabled)
    {
        auto world = profile_world.lock();
        if(!world) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        auto* api = &world->core_api();
        world.reset();

        orion::UpdateExtensionQuery q;
        q.id = orion::ExtensionId(target_id);
        q.update_is_enabled = true;
        q.is_enabled = enabled;
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::update_extension), q);
        if(profile_world.expired()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }
        promise.resolve();
        co_return;
    }

    detached_task uninstall_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        std::string target_id)
    {
        auto world = profile_world.lock();
        if(!world) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        auto* api = &world->core_api();
        world.reset();

        orion::UninstallExtensionQuery q;
        q.id = orion::ExtensionId(target_id);
        const auto reply = co_await async(
            invoke(api, &orion::CoreApi::uninstall_extension), q);
        if(profile_world.expired()) co_return;
        if(reply.err) {
            promise.reject(reply.err.message());
            co_return;
        }
        promise.resolve();
        co_return;
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
};

// ============================================================================
// 8. chrome.sessions / browser.sessions
// ============================================================================

class SessionsApiImpl {
public:
    static constexpr int kMaxSessionResults = 25;

    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void clear_extension(const std::string& extension_id)
    {
        m_tab_values.erase(extension_id);
        m_window_values.erase(extension_id);
    }

    void clear_all()
    {
        m_tab_values.clear();
        m_window_values.clear();
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "getRecentlyClosed") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            int max_results = kMaxSessionResults;
            if(const auto* f = extra_detail::find_prop(args, "filter")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&f->get())) {
                    if(auto mr = extra_detail::get_int_prop(*obj, "maxResults")) {
                        max_results = std::clamp(*mr, 1, kMaxSessionResults);
                    }
                }
            }
            get_recently_closed_async(m_profile_world, std::move(promise), max_results);
            return true;
        }
        if(function == "restore") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto session_id = extra_detail::get_string_prop(args, "sessionId");
            restore_async(m_profile_world, std::move(promise), session_id);
            return true;
        }
        if(function == "setTabValue") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto tab_id = extended_detail::get_int64_prop(args, "tabId");
            const auto key = extra_detail::get_string_prop(args, "key");
            const auto* val = extra_detail::find_prop(args, "value");
            if(!tab_id || !key || !val) {
                promise.reject("sessions.setTabValue requires tabId, key, and value");
                return true;
            }
            m_tab_values[extension_id][*tab_id][*key] = rfl::json::write(*val);
            promise.resolve();
            return true;
        }
        if(function == "getTabValue") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto tab_id = extended_detail::get_int64_prop(args, "tabId");
            const auto key = extra_detail::get_string_prop(args, "key");
            if(!tab_id || !key) {
                promise.reject("sessions.getTabValue requires tabId and key");
                return true;
            }
            if(auto eit = m_tab_values.find(extension_id); eit != m_tab_values.end()) {
                if(auto tit = eit->second.find(*tab_id); tit != eit->second.end()) {
                    if(auto kit = tit->second.find(*key); kit != tit->second.end()) {
                        if(auto parsed = rfl::json::read<rfl::Generic>(kit->second)) {
                            promise.resolve(*parsed);
                            return true;
                        }
                    }
                }
            }
            promise.resolve();
            return true;
        }
        if(function == "removeTabValue") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto tab_id = extended_detail::get_int64_prop(args, "tabId");
            const auto key = extra_detail::get_string_prop(args, "key");
            if(tab_id && key) {
                if(auto eit = m_tab_values.find(extension_id); eit != m_tab_values.end()) {
                    if(auto tit = eit->second.find(*tab_id); tit != eit->second.end()) {
                        tit->second.erase(*key);
                    }
                }
            }
            promise.resolve();
            return true;
        }
        if(function == "setWindowValue") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto win_id = extended_detail::get_int64_prop(args, "windowId");
            const auto key = extra_detail::get_string_prop(args, "key");
            const auto* val = extra_detail::find_prop(args, "value");
            if(!win_id || !key || !val) {
                promise.reject("sessions.setWindowValue requires windowId, key, and value");
                return true;
            }
            m_window_values[extension_id][*win_id][*key] = rfl::json::write(*val);
            promise.resolve();
            return true;
        }
        if(function == "getWindowValue") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto win_id = extended_detail::get_int64_prop(args, "windowId");
            const auto key = extra_detail::get_string_prop(args, "key");
            if(!win_id || !key) {
                promise.reject("sessions.getWindowValue requires windowId and key");
                return true;
            }
            if(auto eit = m_window_values.find(extension_id); eit != m_window_values.end()) {
                if(auto wit = eit->second.find(*win_id); wit != eit->second.end()) {
                    if(auto kit = wit->second.find(*key); kit != wit->second.end()) {
                        if(auto parsed = rfl::json::read<rfl::Generic>(kit->second)) {
                            promise.resolve(*parsed);
                            return true;
                        }
                    }
                }
            }
            promise.resolve();
            return true;
        }
        if(function == "removeWindowValue") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto win_id = extended_detail::get_int64_prop(args, "windowId");
            const auto key = extra_detail::get_string_prop(args, "key");
            if(win_id && key) {
                if(auto eit = m_window_values.find(extension_id); eit != m_window_values.end()) {
                    if(auto wit = eit->second.find(*win_id); wit != eit->second.end()) {
                        wit->second.erase(*key);
                    }
                }
            }
            promise.resolve();
            return true;
        }

        error = "Unknown Sessions function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        if(event == "onChanged") {
            if(command == "add") {
                onChanged.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                onChanged.removeListener(webview, listener, script_world);
                return true;
            }
        }
        error = "Unknown Sessions event: " + event;
        return false;
    }

    v2::Listener<> onChanged;

private:
    static rfl::Generic make_session_for_tab(const orion::RecentlyClosedTabDto& t)
    {
        rfl::Generic::Object tab;
        tab["index"] = 0;
        tab["windowId"] = t.window_id ? static_cast<int>(t.window_id->value) : -1;
        tab["active"] = false;
        tab["pinned"] = false;
        tab["incognito"] = false;
        tab["url"] = t.uri;
        tab["title"] = t.name;
        tab["sessionId"] = "tab:" + std::to_string(t.id.value);

        rfl::Generic::Object session;
        session["lastModified"] = static_cast<double>(t.closed_at.value);
        session["tab"] = std::move(tab);
        return rfl::Generic(std::move(session));
    }

    detached_task get_recently_closed_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        int max_results)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        auto* api = &world->core_api();
        world.reset();

        orion::GetRecentlyClosedTabIdsQuery iq;
        iq.profile_id = pid;
        const auto ids_reply = co_await async(
            invoke(api, &orion::CoreApi::get_recently_closed_tab_ids), iq);
        if(profile_world.expired()) co_return;
        if(ids_reply.err || ids_reply.ids.empty()) {
            promise.resolve(std::vector<rfl::Generic>{});
            co_return;
        }

        std::vector<orion::RecentlyClosedTabId> limited = ids_reply.ids;
        if(static_cast<int>(limited.size()) > max_results) {
            limited.resize(static_cast<size_t>(max_results));
        }
        const auto tabs_reply = co_await async(
            invoke(api, &orion::CoreApi::get_recently_closed_tabs), limited);
        if(profile_world.expired()) co_return;

        std::vector<rfl::Generic> out;
        for(const auto& t : tabs_reply.tabs) {
            out.push_back(make_session_for_tab(t));
        }
        promise.resolve(out);
        co_return;
    }

    detached_task restore_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        std::optional<std::string> session_id)
    {
        auto world = profile_world.lock();
        if(!world || !world->runtime()) {
            promise.reject("Profile world unavailable");
            co_return;
        }
        const orion::ProfileId pid = world->runtime()->profile_id();
        const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
        auto* api = &world->core_api();
        world.reset();

        std::optional<orion::RecentlyClosedTabId> target_id;
        if(session_id && !session_id->empty()) {
            std::string_view sv(*session_id);
            if(sv.starts_with("tab:")) sv.remove_prefix(4);
            if(auto num = extended_detail::parse_int64(sv)) {
                target_id = orion::RecentlyClosedTabId(*num);
            }
        } else {
            orion::GetRecentlyClosedTabIdsQuery iq;
            iq.profile_id = pid;
            const auto ids_reply = co_await async(
                invoke(api, &orion::CoreApi::get_recently_closed_tab_ids), iq);
            if(profile_world.expired()) co_return;
            if(!ids_reply.ids.empty()) {
                target_id = ids_reply.ids.front();
            }
        }
        if(!target_id) {
            promise.reject("No recently closed session available to restore");
            co_return;
        }

        const auto tabs_reply = co_await async(
            invoke(api, &orion::CoreApi::get_recently_closed_tabs),
            std::vector<orion::RecentlyClosedTabId>{*target_id});
        if(profile_world.expired()) co_return;
        if(tabs_reply.tabs.empty()) {
            promise.reject("Recently closed session not found");
            co_return;
        }
        const auto& closed = tabs_reply.tabs.front();

        const auto sel_win = co_await async(
            invoke(api, &orion::CoreApi::get_selected_window_id), pid);
        orion::WindowId win_id = sel_win.window_exists ? sel_win.window_id : orion::WindowId(0);
        if(win_id.value == 0) {
            const auto wins = co_await async(
                invoke(api, &orion::CoreApi::get_windows_by_query), pid);
            if(!wins.windows.empty()) win_id = wins.windows.front().id;
        }
        if(profile_world.expired()) co_return;
        if(win_id.value == 0) {
            promise.reject("No target window available to restore session");
            co_return;
        }

        orion::CreateTabQuery ctq;
        ctq.window_id = win_id;
        ctq.uri = closed.uri;
        ctq.name = closed.name;
        const auto created = co_await async(invoke(api, &orion::CoreApi::create_tab), ctq);
        if(profile_world.expired()) co_return;
        if(created.err) {
            promise.reject(created.err.message());
            co_return;
        }

        orion::DeleteRecentlyClosedTabsQuery dq;
        dq.ids = {*target_id};
        co_await async(invoke(api, &orion::CoreApi::delete_recently_closed_tabs), dq);

        const auto fetched = co_await async(
            invoke(api, &orion::CoreApi::get_tabs),
            std::vector<orion::TabId>{created.id});
        if(profile_world.expired()) co_return;

        rfl::Generic::Object session;
        session["lastModified"] = static_cast<double>(extended_detail::now_epoch_seconds());
        if(!fetched.tabs.empty()) {
            session["tab"] = TabsV2Impl::make_tab_object(fetched.tabs.front(), true, incognito);
        }
        promise.resolve(rfl::Generic(std::move(session)));
        co_return;
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, std::map<int64_t, std::map<std::string, std::string>>> m_tab_values;
    std::map<std::string, std::map<int64_t, std::map<std::string, std::string>>> m_window_values;
};

// ============================================================================
// 9. chrome.identity
// ============================================================================

class IdentityApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    static std::string redirect_url_for(const std::string& extension_id, const std::string& path = {})
    {
        const std::string host = extended_detail::sanitize_redirect_host_id(extension_id);
        return "https://" + host + ".chromiumapp.org/"
            + extended_detail::normalize_extension_relative_path(path);
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);

        if(function == "getRedirectURL") {
            v2::Promise<std::string> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const std::string path = extra_detail::get_string_prop(args, "path").value_or("");
            promise.resolve(redirect_url_for(extension_id, path));
            return true;
        }
        if(function == "launchWebAuthFlow") {
            v2::Promise<std::string> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object details;
            if(const auto* v = extra_detail::find_prop(args, "details")) {
                if(const auto* obj = std::get_if<rfl::Generic::Object>(&v->get())) {
                    details = *obj;
                }
            }
            const auto url = extra_detail::get_string_prop(details, "url");
            if(!url || url->empty()) {
                promise.reject("identity.launchWebAuthFlow requires details.url");
                return true;
            }
            const orion::Uri parsed = orion::Uri::parse_strict(url->c_str());
            const std::string scheme = extra_detail::to_lower_ascii(parsed.scheme());
            if(scheme != "http" && scheme != "https") {
                promise.reject("identity.launchWebAuthFlow requires an http or https URL");
                return true;
            }
            const bool interactive = extra_detail::get_bool_prop(details, "interactive").value_or(false);
            if(!runtime || !runtime->platform_bridge().launch_web_auth_flow) {
                promise.reject("identity.launchWebAuthFlow bridge is unavailable");
                return true;
            }
            const std::string prefix = redirect_url_for(extension_id);
            runtime->platform_bridge().launch_web_auth_flow(
                *url, interactive, prefix,
                [promise](std::optional<std::string> redirect_url, std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                    } else if(redirect_url && !redirect_url->empty()) {
                        promise.resolve(*redirect_url);
                    } else {
                        promise.reject("Authorization page did not redirect");
                    }
                });
            return true;
        }

        error = "Unknown Identity function: " + function;
        return false;
    }

    bool handle_event(
        int, const std::string& event, const std::string&, const std::string&,
        orion::bridge::WebViewBridge&, const std::string&, const std::string&,
        v2::SecurityProfile, std::string& error)
    {
        error = "Unknown Identity event: " + event;
        return false;
    }

private:
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
};

// ============================================================================
// 10. chrome.privacy + chrome.proxy (ChromeSetting-shaped)
// ============================================================================

class PrivacyProxyApiImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void clear_extension(const std::string& extension_id)
    {
        for(auto it = m_overrides.begin(); it != m_overrides.end();) {
            if(it->second.controller_extension_id == extension_id) {
                it = m_overrides.erase(it);
            } else {
                ++it;
            }
        }
    }

    void clear_all()
    {
        m_overrides.clear();
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        const rfl::Generic::Object args = extended_detail::parse_args_object(arguments_json);
        const std::string key = extra_detail::get_string_prop(args, "key").value_or("");
        if(key.empty()) {
            error = "PrivacyProxy call missing setting key";
            return false;
        }

        if(function == "get") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            promise.resolve(build_setting_result(key, extension_id));
            return true;
        }
        if(function == "set") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto* details_val = extra_detail::find_prop(args, "details");
            const auto* details = details_val
                ? std::get_if<rfl::Generic::Object>(&details_val->get())
                : nullptr;
            const auto* val = details ? extra_detail::find_prop(*details, "value") : nullptr;
            if(!val) {
                promise.reject("ChromeSetting.set requires details.value");
                return true;
            }
            m_overrides[key] = SettingOverride{
                .value_json = rfl::json::write(*val),
                .controller_extension_id = extension_id,
            };
            notify_change(key);
            promise.resolve();
            return true;
        }
        if(function == "clear") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            auto it = m_overrides.find(key);
            if(it != m_overrides.end() && it->second.controller_extension_id == extension_id) {
                m_overrides.erase(it);
                notify_change(key);
            }
            promise.resolve();
            return true;
        }

        error = "Unknown PrivacyProxy function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        if(event == "onChange") {
            if(command == "add") {
                onChange.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                onChange.removeListener(webview, listener, script_world);
                return true;
            }
        }
        if(event == "onProxyError") {
            if(command == "add") {
                onProxyError.addListener(webview, listener, registration_arguments_json, extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                onProxyError.removeListener(webview, listener, script_world);
                return true;
            }
        }
        error = "Unknown PrivacyProxy event: " + event;
        return false;
    }

    v2::Listener<rfl::Generic> onChange;
    v2::Listener<rfl::Generic> onProxyError;

private:
    struct SettingOverride {
        std::string value_json;
        std::string controller_extension_id;
    };

    static rfl::Generic default_value_for(const std::string& key)
    {
        if(key == "privacy.network.webRTCIPHandlingPolicy") {
            return rfl::Generic(std::string("default"));
        }
        if(key == "privacy.websites.cookieConfig") {
            rfl::Generic::Object cfg;
            cfg["behavior"] = std::string("allow_all");
            cfg["nonPersistentCookies"] = false;
            return rfl::Generic(std::move(cfg));
        }
        if(key == "proxy.settings") {
            rfl::Generic::Object cfg;
            cfg["mode"] = std::string("system");
            return rfl::Generic(std::move(cfg));
        }
        if(key == "privacy.websites.doNotTrackEnabled"
            || key == "privacy.websites.hyperlinkAuditingEnabled"
            || key == "privacy.websites.topicsEnabled"
            || key == "privacy.websites.fledgeEnabled"
            || key == "privacy.websites.adMeasurementEnabled") {
            return rfl::Generic(false);
        }
        return rfl::Generic(true);
    }

    rfl::Generic build_setting_result(
        const std::string& key,
        const std::string& caller_extension_id) const
    {
        rfl::Generic::Object obj;
        auto it = m_overrides.find(key);
        if(it != m_overrides.end()) {
            auto parsed = rfl::json::read<rfl::Generic>(it->second.value_json);
            obj["value"] = parsed ? std::move(*parsed) : default_value_for(key);
            obj["levelOfControl"] = (it->second.controller_extension_id == caller_extension_id)
                ? std::string("controlled_by_this_extension")
                : std::string("controlled_by_other_extensions");
        } else {
            obj["value"] = default_value_for(key);
            obj["levelOfControl"] = std::string("controllable_by_this_extension");
        }
        return rfl::Generic(std::move(obj));
    }

    void notify_change(const std::string& key)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        if(!runtime) return;
        const auto exts = runtime->get_extensions();
        if(!exts) return;
        for(const auto& weak_ext : *exts) {
            auto ext = weak_ext.lock();
            if(!ext) continue;
            const std::string ext_id = ext->extension_id().value;
            const rfl::Generic details = build_setting_result(key, ext_id);
            onChange.notify_extension_if(
                ext_id,
                [&key](orion::bridge::WebViewBridge&, const auto& reg) {
                    const auto reg_obj = extended_detail::parse_args_object(reg.arguments_json);
                    const auto reg_key = extra_detail::get_string_prop(reg_obj, "key");
                    return !reg_key || *reg_key == key;
                },
                details);
        }
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, SettingOverride> m_overrides;
};

// ============================================================================
// JS bindings for extended APIs
// ============================================================================

inline std::string
extended_apis_script_source(
    const std::vector<std::string>& permissions,
    const std::string& manifest_json,
    v2::SecurityProfile security_profile)
{
    if(security_profile == v2::SecurityProfile::ContentScript) {
        return {};
    }

    const auto has_perm = [&](const char* p) {
        return std::find(permissions.begin(), permissions.end(), p) != permissions.end();
    };

    bool manifest_has_side_panel = false;
    bool manifest_has_sidebar_action = false;
    if(!manifest_json.empty()) {
        if(auto parsed = rfl::json::read<rfl::Generic>(strip_utf8_bom(manifest_json))) {
            if(const auto* root = std::get_if<rfl::Generic::Object>(&parsed->get())) {
                manifest_has_side_panel = extra_detail::find_prop(*root, "side_panel") != nullptr;
                manifest_has_sidebar_action = extra_detail::find_prop(*root, "sidebar_action") != nullptr;
            }
        }
    }

    const bool enable_bookmarks = has_perm("bookmarks");
    const bool enable_history = has_perm("history");
    const bool enable_downloads = has_perm("downloads");
    const bool enable_side_panel = has_perm("sidePanel") || manifest_has_side_panel || manifest_has_sidebar_action;
    const bool enable_offscreen = has_perm("offscreen");
    const bool enable_user_scripts = has_perm("userScripts");
    const bool enable_sessions = has_perm("sessions");
    const bool enable_identity = has_perm("identity");
    const bool enable_privacy = has_perm("privacy");
    const bool enable_proxy = has_perm("proxy");
    const bool enable_full_management = has_perm("management");

    std::ostringstream ss;
    ss << R"extjs(
(function(){
    if(!window.__bridge_v2__) return;
    const bridge = window.__bridge_v2__;
    window.chrome = window.chrome || {};
    window.browser = window.browser || {};

    function callNative(clazz, fn, args, callback) {
        const p = bridge.postMessage(clazz, fn, args || {});
        if(typeof callback === "function") {
            p.then(
                value => callback(value),
                error => bridge.callbackWithError(callback, error)
            );
            return undefined;
        }
        return p;
    }

    function makeEvent(clazz, eventName, regArgs) {
        return {
            addListener(listener) {
                if(typeof listener !== "function") throw new TypeError(clazz + "." + eventName + ".addListener requires a function");
                bridge.addListener(clazz, eventName, listener, [], regArgs || {});
            },
            removeListener(listener) {
                bridge.removeListener(clazz, eventName, listener);
            },
            hasListener(listener) {
                return bridge.hasListener(clazz, eventName, listener);
            },
            hasListeners() {
                return bridge.hasListeners(clazz, eventName);
            }
        };
    }

    function makeChromeSetting(key) {
        return {
            get(details, callback) {
                if(typeof details === "function") { callback = details; details = {}; }
                return callNative("PrivacyProxy", "get", {key, details: details || {}}, callback);
            },
            set(details, callback) {
                return callNative("PrivacyProxy", "set", {key, details: details || {}}, callback);
            },
            clear(details, callback) {
                if(typeof details === "function") { callback = details; details = {}; }
                return callNative("PrivacyProxy", "clear", {key, details: details || {}}, callback);
            },
            onChange: makeEvent("PrivacyProxy", "onChange", {key})
        };
    }
)extjs";

    if(enable_bookmarks) {
        ss << R"extjs(
    if(!window.chrome.bookmarks) {
        const bookmarksApi = {
            MAX_WRITE_OPERATIONS_PER_HOUR: 1000000,
            MAX_SUSTAINED_WRITE_OPERATIONS_PER_MINUTE: 1000000,
            get(idOrIdList, callback) {
                return callNative("Bookmarks", "get", {idOrIdList}, callback);
            },
            getTree(callback) {
                return callNative("Bookmarks", "getTree", {}, callback);
            },
            getSubTree(id, callback) {
                return callNative("Bookmarks", "getSubTree", {id}, callback);
            },
            getChildren(id, callback) {
                return callNative("Bookmarks", "getChildren", {id}, callback);
            },
            getRecent(numberOfItems, callback) {
                return callNative("Bookmarks", "getRecent", {numberOfItems}, callback);
            },
            search(query, callback) {
                return callNative("Bookmarks", "search", {query}, callback);
            },
            create(bookmark, callback) {
                return callNative("Bookmarks", "create", {bookmark: bookmark || {}}, callback);
            },
            update(id, changes, callback) {
                return callNative("Bookmarks", "update", {id, changes: changes || {}}, callback);
            },
            move(id, destination, callback) {
                return callNative("Bookmarks", "move", {id, destination: destination || {}}, callback);
            },
            remove(id, callback) {
                return callNative("Bookmarks", "remove", {id}, callback);
            },
            removeTree(id, callback) {
                return callNative("Bookmarks", "removeTree", {id}, callback);
            },
            onCreated: makeEvent("Bookmarks", "onCreated"),
            onRemoved: makeEvent("Bookmarks", "onRemoved"),
            onChanged: makeEvent("Bookmarks", "onChanged"),
            onMoved: makeEvent("Bookmarks", "onMoved")
        };
        window.chrome.bookmarks = window.browser.bookmarks = bookmarksApi;
    }
)extjs";
    }

    if(enable_history) {
        ss << R"extjs(
    if(!window.chrome.history) {
        const historyApi = {
            search(query, callback) {
                return callNative("History", "search", {query: query || {}}, callback);
            },
            getVisits(details, callback) {
                return callNative("History", "getVisits", {details: details || {}}, callback);
            },
            addUrl(details, callback) {
                return callNative("History", "addUrl", {details: details || {}}, callback);
            },
            deleteUrl(details, callback) {
                return callNative("History", "deleteUrl", {details: details || {}}, callback);
            },
            deleteRange(range, callback) {
                return callNative("History", "deleteRange", {range: range || {}}, callback);
            },
            deleteAll(callback) {
                return callNative("History", "deleteAll", {}, callback);
            },
            onVisited: makeEvent("History", "onVisited"),
            onVisitRemoved: makeEvent("History", "onVisitRemoved")
        };
        window.chrome.history = window.browser.history = historyApi;
    }
)extjs";
    }

    if(enable_downloads) {
        ss << R"extjs(
    if(!window.chrome.downloads) {
        const downloadsApi = {
            FilenameConflictAction: { UNIQUIFY: "uniquify", OVERWRITE: "overwrite", PROMPT: "prompt" },
            State: { IN_PROGRESS: "in_progress", INTERRUPTED: "interrupted", COMPLETE: "complete" },
            DangerType: { FILE: "file", URL: "url", CONTENT: "content", UNCOMMON: "uncommon", HOST: "host", UNWANTED: "unwanted", SAFE: "safe", ACCEPTED: "accepted" },
            download(options, callback) {
                return callNative("Downloads", "download", {options: options || {}}, callback);
            },
            search(query, callback) {
                if(typeof query === "function") { callback = query; query = {}; }
                return callNative("Downloads", "search", {query: query || {}}, callback);
            },
            cancel(downloadId, callback) {
                return callNative("Downloads", "cancel", {downloadId}, callback);
            },
            open(downloadId, callback) {
                return callNative("Downloads", "open", {downloadId}, callback);
            },
            show(downloadId, callback) {
                return callNative("Downloads", "show", {downloadId}, callback);
            },
            showDefaultFolder(callback) {
                return callNative("Downloads", "showDefaultFolder", {}, callback);
            },
            erase(query, callback) {
                if(typeof query === "function") { callback = query; query = {}; }
                return callNative("Downloads", "erase", {query: query || {}}, callback);
            },
            removeFile(downloadId, callback) {
                return callNative("Downloads", "removeFile", {downloadId}, callback);
            },
            onCreated: makeEvent("Downloads", "onCreated"),
            onChanged: makeEvent("Downloads", "onChanged")
        };
        window.chrome.downloads = window.browser.downloads = downloadsApi;
    }
)extjs";
    }

    if(enable_side_panel) {
        ss << R"extjs(
    if(!window.chrome.sidePanel) {
        const sidePanelApi = {
            setOptions(options, callback) {
                return callNative("SidePanel", "setOptions", {options: options || {}}, callback);
            },
            getOptions(options, callback) {
                if(typeof options === "function") { callback = options; options = {}; }
                return callNative("SidePanel", "getOptions", {options: options || {}}, callback);
            },
            setPanelBehavior(behavior, callback) {
                return callNative("SidePanel", "setPanelBehavior", {behavior: behavior || {}}, callback);
            },
            getPanelBehavior(callback) {
                return callNative("SidePanel", "getPanelBehavior", {}, callback);
            },
            open(options, callback) {
                if(typeof options === "function") { callback = options; options = {}; }
                return callNative("SidePanel", "open", {options: options || {}}, callback);
            },
            close(options, callback) {
                if(typeof options === "function") { callback = options; options = {}; }
                return callNative("SidePanel", "close", {options: options || {}}, callback);
            }
        };
        window.chrome.sidePanel = window.browser.sidePanel = sidePanelApi;
    }
    if(!window.browser.sidebarAction) {
        const sidebarActionApi = {
            setPanel(details, callback) {
                return callNative("SidePanel", "setPanel", {details: details || {}}, callback);
            },
            getPanel(details, callback) {
                if(typeof details === "function") { callback = details; details = {}; }
                return callNative("SidePanel", "getPanel", {details: details || {}}, callback);
            },
            setTitle(details, callback) {
                return callNative("SidePanel", "setTitle", {details: details || {}}, callback);
            },
            getTitle(details, callback) {
                if(typeof details === "function") { callback = details; details = {}; }
                return callNative("SidePanel", "getTitle", {details: details || {}}, callback);
            },
            setIcon(details, callback) {
                return callNative("SidePanel", "setIcon", {details: details || {}}, callback);
            },
            open(callback) {
                return callNative("SidePanel", "open", {options: {}}, callback);
            },
            close(callback) {
                return callNative("SidePanel", "close", {options: {}}, callback);
            },
            toggle(callback) {
                return callNative("SidePanel", "toggle", {}, callback);
            },
            isOpen(details, callback) {
                if(typeof details === "function") { callback = details; details = {}; }
                return callNative("SidePanel", "isOpen", {details: details || {}}, callback);
            }
        };
        window.browser.sidebarAction = window.chrome.sidebarAction = sidebarActionApi;
    }
)extjs";
    }

    if(enable_offscreen) {
        ss << R"extjs(
    if(!window.chrome.offscreen) {
        const offscreenApi = {
            Reason: {
                TESTING: "TESTING",
                AUDIO_PLAYBACK: "AUDIO_PLAYBACK",
                IFRAME_SCRIPTING: "IFRAME_SCRIPTING",
                DOM_SCRAPING: "DOM_SCRAPING",
                BLOBS: "BLOBS",
                DOM_PARSER: "DOM_PARSER",
                USER_MEDIA: "USER_MEDIA",
                DISPLAY_MEDIA: "DISPLAY_MEDIA",
                WEB_RTC: "WEB_RTC",
                CLIPBOARD: "CLIPBOARD",
                LOCAL_STORAGE: "LOCAL_STORAGE",
                WORKERS: "WORKERS",
                BATTERY_STATUS: "BATTERY_STATUS",
                MATCH_MEDIA: "MATCH_MEDIA",
                GEOLOCATION: "GEOLOCATION"
            },
            createDocument(parameters, callback) {
                return callNative("Offscreen", "createDocument", {parameters: parameters || {}}, callback);
            },
            closeDocument(callback) {
                return callNative("Offscreen", "closeDocument", {}, callback);
            },
            hasDocument(callback) {
                return callNative("Offscreen", "hasDocument", {}, callback);
            }
        };
        window.chrome.offscreen = window.browser.offscreen = offscreenApi;
    }
)extjs";
    }

    if(enable_user_scripts) {
        ss << R"extjs(
    if(!window.chrome.userScripts) {
        const userScriptsApi = {
            ExecutionWorld: { MAIN: "MAIN", USER_SCRIPT: "USER_SCRIPT" },
            register(scripts, callback) {
                return callNative("UserScripts", "register", {scripts: scripts || []}, callback);
            },
            getScripts(filter, callback) {
                if(typeof filter === "function") { callback = filter; filter = undefined; }
                return callNative("UserScripts", "getScripts", filter ? {filter} : {}, callback);
            },
            update(scripts, callback) {
                return callNative("UserScripts", "update", {scripts: scripts || []}, callback);
            },
            unregister(filter, callback) {
                if(typeof filter === "function") { callback = filter; filter = undefined; }
                return callNative("UserScripts", "unregister", filter ? {filter} : {}, callback);
            },
            configureWorld(properties, callback) {
                return callNative("UserScripts", "configureWorld", {properties: properties || {}}, callback);
            }
        };
        window.chrome.userScripts = window.browser.userScripts = userScriptsApi;
    }
)extjs";
    }

    // chrome.management (getSelf & uninstallSelf are always available; full API when "management" permission granted)
    ss << R"extjs(
    if(!window.chrome.management) {
        const managementApi = {
            getSelf(callback) {
                return callNative("Management", "getSelf", {}, callback);
            },
            uninstallSelf(options, callback) {
                if(typeof options === "function") { callback = options; options = {}; }
                return callNative("Management", "uninstallSelf", {options: options || {}}, callback);
            }
        };
)extjs";
    if(enable_full_management) {
        ss << R"extjs(
        managementApi.getAll = function(callback) {
            return callNative("Management", "getAll", {}, callback);
        };
        managementApi.get = function(id, callback) {
            return callNative("Management", "get", {id}, callback);
        };
        managementApi.setEnabled = function(id, enabled, callback) {
            return callNative("Management", "setEnabled", {id, enabled: !!enabled}, callback);
        };
        managementApi.getPermissionWarningsById = function(id, callback) {
            return callNative("Management", "getPermissionWarningsById", {id}, callback);
        };
        managementApi.onInstalled = makeEvent("Management", "onInstalled");
        managementApi.onUninstalled = makeEvent("Management", "onUninstalled");
        managementApi.onEnabled = makeEvent("Management", "onEnabled");
        managementApi.onDisabled = makeEvent("Management", "onDisabled");
)extjs";
    }
    ss << R"extjs(
        window.chrome.management = window.browser.management = managementApi;
    }
)extjs";

    if(enable_sessions) {
        ss << R"extjs(
    if(!window.chrome.sessions) {
        const sessionsApi = {
            MAX_SESSION_RESULTS: 25,
            getRecentlyClosed(filter, callback) {
                if(typeof filter === "function") { callback = filter; filter = undefined; }
                return callNative("Sessions", "getRecentlyClosed", filter ? {filter} : {}, callback);
            },
            restore(sessionId, callback) {
                if(typeof sessionId === "function") { callback = sessionId; sessionId = undefined; }
                return callNative("Sessions", "restore", sessionId !== undefined ? {sessionId} : {}, callback);
            },
            setTabValue(tabId, key, value, callback) {
                return callNative("Sessions", "setTabValue", {tabId, key, value}, callback);
            },
            getTabValue(tabId, key, callback) {
                return callNative("Sessions", "getTabValue", {tabId, key}, callback);
            },
            removeTabValue(tabId, key, callback) {
                return callNative("Sessions", "removeTabValue", {tabId, key}, callback);
            },
            setWindowValue(windowId, key, value, callback) {
                return callNative("Sessions", "setWindowValue", {windowId, key, value}, callback);
            },
            getWindowValue(windowId, key, callback) {
                return callNative("Sessions", "getWindowValue", {windowId, key}, callback);
            },
            removeWindowValue(windowId, key, callback) {
                return callNative("Sessions", "removeWindowValue", {windowId, key}, callback);
            },
            onChanged: makeEvent("Sessions", "onChanged")
        };
        window.chrome.sessions = window.browser.sessions = sessionsApi;
    }
)extjs";
    }

    if(enable_identity) {
        ss << R"extjs(
    if(!window.chrome.identity) {
        const identityApi = {
            getRedirectURL(path) {
                const rawId = (window.chrome.runtime && window.chrome.runtime.id) ? String(window.chrome.runtime.id) : "extension";
                const host = rawId.toLowerCase().replace(/[^a-z0-9-]/g, "").replace(/^-+|-+$/g, "") || "extension";
                const cleanPath = path ? String(path).replace(/^\/+/, "") : "";
                return "https://" + host + ".chromiumapp.org/" + cleanPath;
            },
            launchWebAuthFlow(details, callback) {
                return callNative("Identity", "launchWebAuthFlow", {details: details || {}}, callback);
            }
        };
        window.chrome.identity = window.browser.identity = identityApi;
    }
)extjs";
    }

    if(enable_privacy) {
        ss << R"extjs(
    if(!window.chrome.privacy) {
        const privacyApi = {
            IPHandlingPolicy: {
                DEFAULT: "default",
                DEFAULT_PUBLIC_AND_PRIVATE_INTERFACES: "default_public_and_private_interfaces",
                DEFAULT_PUBLIC_INTERFACE_ONLY: "default_public_interface_only",
                DISABLE_NON_PROXIED_UDP: "disable_non_proxied_udp"
            },
            network: {
                networkPredictionEnabled: makeChromeSetting("privacy.network.networkPredictionEnabled"),
                webRTCIPHandlingPolicy: makeChromeSetting("privacy.network.webRTCIPHandlingPolicy"),
                webRTCMultipleRoutesEnabled: makeChromeSetting("privacy.network.webRTCMultipleRoutesEnabled"),
                webRTCNonProxiedUdpEnabled: makeChromeSetting("privacy.network.webRTCNonProxiedUdpEnabled")
            },
            services: {
                alternateErrorPagesEnabled: makeChromeSetting("privacy.services.alternateErrorPagesEnabled"),
                autofillEnabled: makeChromeSetting("privacy.services.autofillEnabled"),
                autofillAddressEnabled: makeChromeSetting("privacy.services.autofillAddressEnabled"),
                autofillCreditCardEnabled: makeChromeSetting("privacy.services.autofillCreditCardEnabled"),
                passwordSavingEnabled: makeChromeSetting("privacy.services.passwordSavingEnabled"),
                safeBrowsingEnabled: makeChromeSetting("privacy.services.safeBrowsingEnabled"),
                safeBrowsingExtendedReportingEnabled: makeChromeSetting("privacy.services.safeBrowsingExtendedReportingEnabled"),
                searchSuggestEnabled: makeChromeSetting("privacy.services.searchSuggestEnabled"),
                spellingServiceEnabled: makeChromeSetting("privacy.services.spellingServiceEnabled"),
                translationServiceEnabled: makeChromeSetting("privacy.services.translationServiceEnabled")
            },
            websites: {
                thirdPartyCookiesAllowed: makeChromeSetting("privacy.websites.thirdPartyCookiesAllowed"),
                topicsEnabled: makeChromeSetting("privacy.websites.topicsEnabled"),
                fledgeEnabled: makeChromeSetting("privacy.websites.fledgeEnabled"),
                adMeasurementEnabled: makeChromeSetting("privacy.websites.adMeasurementEnabled"),
                hyperlinkAuditingEnabled: makeChromeSetting("privacy.websites.hyperlinkAuditingEnabled"),
                referrersEnabled: makeChromeSetting("privacy.websites.referrersEnabled"),
                doNotTrackEnabled: makeChromeSetting("privacy.websites.doNotTrackEnabled"),
                protectedContentEnabled: makeChromeSetting("privacy.websites.protectedContentEnabled"),
                cookieConfig: makeChromeSetting("privacy.websites.cookieConfig")
            }
        };
        window.chrome.privacy = window.browser.privacy = privacyApi;
    }
)extjs";
    }

    if(enable_proxy) {
        ss << R"extjs(
    if(!window.chrome.proxy) {
        const proxyApi = {
            settings: makeChromeSetting("proxy.settings"),
            onProxyError: makeEvent("PrivacyProxy", "onProxyError")
        };
        window.chrome.proxy = window.browser.proxy = proxyApi;
    }
)extjs";
    }

    ss << "})();\n";
    return ss.str();
}

} // namespace WebExtensions
