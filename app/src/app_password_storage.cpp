#include "app_password_storage.h"

#include "platform/icp/icp_client.h"
#include "platform/libsecret/libsecret.h"

#include <common/src/defer.h>
#include <common/src/log.h>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <glib.h>
#include <jsc/jsc.h>
#include "util/jsc_util.h"
#endif

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace orion {

namespace {

constexpr int64_t kIcpPasswordIdBase = 1'000'000'000LL;
constexpr size_t kMaxEphemeralCacheEntries = 64;
constexpr auto kEphemeralCacheTtl = std::chrono::seconds(30);

PasswordItemId
make_icp_item_id(const std::string& url, const std::string& username)
{
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : url) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    h ^= 0xFFU;
    h *= 1099511628211ULL;
    for (unsigned char c : username) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    const int64_t offset = static_cast<int64_t>(h % 999'999'999ULL) + 1;
    return PasswordItemId(kIcpPasswordIdBase + offset);
}

PasswordItemDto
to_password_item_dto(const icp::Credential& cred)
{
    return PasswordItemDto{
        .id = make_icp_item_id(cred.url, cred.username),
        .profile_id = ProfileId(1),
        .url = cred.url,
        .username = cred.username,
        .password = cred.password,
        .verification_key = "",
        .verification_code = cred.verification_code,
    };
}

struct EphemeralEntry {
    PasswordItemDto item;
    std::chrono::steady_clock::time_point stored_at;
};

struct EphemeralIcpCache {
    std::mutex mutex;
    std::unordered_map<int64_t, EphemeralEntry> by_id;

    void put(const std::vector<PasswordItemDto>& items)
    {
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex);
        prune_locked(now);
        for (const auto& item : items) {
            if (by_id.size() >= kMaxEphemeralCacheEntries && by_id.find(item.id.value) == by_id.end()) {
                evict_oldest_locked();
            }
            by_id[item.id.value] = EphemeralEntry{
                .item = item,
                .stored_at = now,
            };
        }
    }

    bool lookup_all(const std::vector<PasswordItemId>& requested_icp_ids, std::vector<PasswordItemDto>* out)
    {
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex);
        prune_locked(now);
        std::vector<PasswordItemDto> found;
        found.reserve(requested_icp_ids.size());
        for (const auto& id : requested_icp_ids) {
            auto it = by_id.find(id.value);
            if (it == by_id.end()) {
                return false;
            }
            found.push_back(it->second.item);
        }
        out->insert(out->end(), found.begin(), found.end());
        return true;
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(mutex);
        by_id.clear();
    }

private:
    void prune_locked(std::chrono::steady_clock::time_point now)
    {
        for (auto it = by_id.begin(); it != by_id.end();) {
            if (now - it->second.stored_at > kEphemeralCacheTtl) {
                it = by_id.erase(it);
            } else {
                ++it;
            }
        }
    }

    void evict_oldest_locked()
    {
        if (by_id.empty()) {
            return;
        }
        auto oldest = by_id.begin();
        for (auto it = std::next(by_id.begin()); it != by_id.end(); ++it) {
            if (it->second.stored_at < oldest->second.stored_at) {
                oldest = it;
            }
        }
        by_id.erase(oldest);
    }
};

EphemeralIcpCache g_ephemeral_icp_cache;

std::string
xdg_config_home()
{
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        return std::string(xdg);
    }
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        return std::string(home) + "/.config";
    }
    return "";
}

std::string
xdg_data_home()
{
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] != '\0') {
        return std::string(xdg);
    }
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        return std::string(home) + "/.local/share";
    }
    return "";
}

std::string
icp_vault_path()
{
    const std::string cfg = xdg_config_home();
    return cfg.empty() ? "" : (cfg + "/icp/vault.enc");
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#ifndef NDEBUG
bool
is_regular_file(const std::string& path)
{
    struct stat st{};
    return !path.empty() && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
#endif

bool
is_trusted_executable_file(const std::string& path)
{
    if (path.empty()) {
        return false;
    }
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (access(path.c_str(), X_OK) != 0) {
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return false;
    }
    const uid_t uid = getuid();
    if (st.st_uid != uid && st.st_uid != 0) {
        return false;
    }
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        struct stat dir_st{};
        if (stat(parent.c_str(), &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
            return false;
        }
        if ((dir_st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
            return false;
        }
        if (dir_st.st_uid != uid && dir_st.st_uid != 0) {
            return false;
        }
    }
    return true;
}

std::mutex g_legacy_icp_mutex;
bool g_legacy_icp_loaded = false;
time_t g_legacy_icp_mtime = 0;
off_t g_legacy_icp_size = 0;
std::vector<PasswordItemDto> g_legacy_icp_cached;

std::string
find_icp_helper_path()
{
#ifndef NDEBUG
    const char* helper_env = std::getenv("ORION_ICP_HELPER");
    if (helper_env && helper_env[0] != '\0' && is_regular_file(helper_env)) {
        return std::string(helper_env);
    }
#endif

    const std::string cfg = xdg_config_home();
    if (!cfg.empty()) {
        const std::string candidate = cfg + "/icp/orion-export";
        if (is_trusted_executable_file(candidate)) {
            return candidate;
        }
    }

    const std::string data = xdg_data_home();
    if (!data.empty()) {
        const std::string candidate = data + "/icp/orion-export";
        if (is_trusted_executable_file(candidate)) {
            return candidate;
        }
    }

    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        const std::string local_candidates[] = {
            std::string(home) + "/.local/lib/cirrus/orion-icp-export",
            std::string(home) + "/.local/bin/orion-icp-export",
        };
        for (const auto& candidate : local_candidates) {
            if (is_trusted_executable_file(candidate)) {
                return candidate;
            }
        }
    }

    static const char* const kSystemCandidates[] = {
        "/usr/local/lib/cirrus/orion-icp-export",
        "/usr/lib/cirrus/orion-icp-export",
        "/usr/local/bin/orion-icp-export",
        "/usr/bin/orion-icp-export",
    };
    for (const char* candidate : kSystemCandidates) {
        if (is_trusted_executable_file(candidate)) {
            return std::string(candidate);
        }
    }

#ifndef NDEBUG
    gchar* in_path = g_find_program_in_path("orion-icp-export");
    if (in_path) {
        std::string found(in_path);
        g_free(in_path);
        if (is_trusted_executable_file(found)) {
            return found;
        }
    }
#endif
    return "";
}

std::vector<PasswordItemDto>
load_icp_password_items_legacy_fallback()
{
    std::lock_guard<std::mutex> lock(g_legacy_icp_mutex);

    const std::string vault = icp_vault_path();
    if (vault.empty()) {
        return {};
    }

    struct stat st{};
    if (stat(vault.c_str(), &st) != 0) {
        g_legacy_icp_loaded = false;
        g_legacy_icp_cached.clear();
        return {};
    }

    if (g_legacy_icp_loaded && st.st_mtime == g_legacy_icp_mtime && st.st_size == g_legacy_icp_size) {
        return g_legacy_icp_cached;
    }

    const std::string helper = find_icp_helper_path();
    if (helper.empty()) {
        return g_legacy_icp_cached;
    }

    std::vector<gchar*> argv;
#ifndef NDEBUG
    const char* py_env = std::getenv("ORION_ICP_PYTHON");
    if (py_env && py_env[0] != '\0' && is_regular_file(py_env)) {
        argv.push_back(const_cast<gchar*>(py_env));
    }
#endif
    argv.push_back(const_cast<gchar*>(helper.c_str()));
    argv.push_back(nullptr);

    gchar* stdout_buf = nullptr;
    gchar* stderr_buf = nullptr;
    gint exit_status = 0;
    GError* gerr = nullptr;
    defer([&] {
        g_free(stdout_buf);
        g_free(stderr_buf);
        if (gerr) {
            g_clear_error(&gerr);
        }
    });

    const gboolean ok = g_spawn_sync(
        nullptr,
        argv.data(),
        nullptr,
        G_SPAWN_DEFAULT,
        nullptr,
        nullptr,
        &stdout_buf,
        &stderr_buf,
        &exit_status,
        &gerr
    );

    if (!ok || exit_status != 0 || !stdout_buf || stdout_buf[0] == '\0') {
        log_warning("iCloud Keychain fallback bridge failed (status=%d): %s",
            exit_status, gerr ? gerr->message : "empty output");
        return g_legacy_icp_cached;
    }

    JSCContext* ctx = jsc_context_new();
    defer([ctx] { g_object_unref(ctx); });

    JSCValue* json_str = jsc_value_new_string(ctx, stdout_buf);
    JSCValue* fn = jsc_context_evaluate(ctx, "JSON.parse", -1);
    JSCValue* array = jsc_value_function_call(fn, JSC_TYPE_VALUE, json_str, G_TYPE_NONE);
    if (!array || !jsc_value_is_array(array)) {
        log_warning("iCloud Keychain fallback bridge returned invalid JSON");
        return g_legacy_icp_cached;
    }

    JSCValue* len_val = jsc_value_object_get_property(array, "length");
    const gint32 length = len_val ? jsc_value_to_int32(len_val) : 0;

    std::vector<PasswordItemDto> parsed;
    parsed.reserve(length > 0 ? static_cast<size_t>(length) : 0);

    for (gint32 i = 0; i < length; ++i) {
        JSCValue* obj = jsc_value_object_get_property_at_index(array, i);
        if (!obj || !jsc_value_is_object(obj)) {
            continue;
        }

        std::string url = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "url"));
        std::string username = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "username"));
        if (url.empty()) {
            continue;
        }

        PasswordItemDto item{
            .id = make_icp_item_id(url, username),
            .profile_id = ProfileId(1),
            .url = std::move(url),
            .username = std::move(username),
            .password = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "password")),
            .verification_key = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "verification_key")),
            .verification_code = "",
        };
        parsed.push_back(std::move(item));
    }

    log_info("Loaded %zu iCloud Keychain credentials via fallback helper from %s", parsed.size(), vault.c_str());
    g_legacy_icp_cached = std::move(parsed);
    g_legacy_icp_mtime = st.st_mtime;
    g_legacy_icp_size = st.st_size;
    g_legacy_icp_loaded = true;
    return g_legacy_icp_cached;
}
#endif

void
append_deduplicated(std::vector<PasswordItemDto>* out_items, const std::vector<PasswordItemDto>& extra)
{
    if (!out_items || extra.empty()) {
        return;
    }
    std::set<std::pair<std::string, std::string>> seen;
    for (const auto& existing : *out_items) {
        seen.emplace(existing.url, existing.username);
    }
    out_items->reserve(out_items->size() + extra.size());
    for (const auto& item : extra) {
        if (seen.find({item.url, item.username}) == seen.end()) {
            seen.emplace(item.url, item.username);
            out_items->push_back(item);
        }
    }
}

std::vector<PasswordItemDto>
convert_daemon_credentials(const std::vector<icp::Credential>& creds)
{
    std::vector<PasswordItemDto> out;
    out.reserve(creds.size());
    for (const auto& cred : creds) {
        if (!cred.url.empty()) {
            out.push_back(to_password_item_dto(cred));
        }
    }
    return out;
}

class LibsecretPasswordStorage final : public PasswordStorage {
public:
    Error
    upsert_password_items(const char* app_id, const std::vector<PasswordItemDto>& items) override
    {
        std::vector<PasswordItemDto> local_items;
        local_items.reserve(items.size());
        for (const auto& item : items) {
            if (item.id.value < kIcpPasswordIdBase) {
                local_items.push_back(item);
            }
        }
        return libsecret::upsert_password_items(app_id, local_items);
    }

    Error
    get_password_items(const char* app_id, std::vector<PasswordItemDto>* out_items) override
    {
        VERIFY(libsecret::get_password_items(app_id, out_items));

        if (!out_items) {
            SUCCEED();
        }

        icp::ensure_daemon_running();
        const icp::QueryReply reply = icp::list_all();
        if (reply.connected) {
            if (reply.ok) {
                append_deduplicated(out_items, convert_daemon_credentials(reply.credentials));
            } else if (!reply.error.empty()) {
                log_warning("iCloud Keychain daemon list_all failed: %s", reply.error.c_str());
            }
            SUCCEED();
        }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        append_deduplicated(out_items, load_icp_password_items_legacy_fallback());
#endif
        SUCCEED();
    }

    Error
    get_password_items_by_authority(
        const char* app_id,
        const std::string& authority,
        std::vector<PasswordItemDto>* out_items) override
    {
        VERIFY(libsecret::get_password_items(app_id, out_items));

        if (!out_items || authority.empty()) {
            SUCCEED();
        }

        icp::ensure_daemon_running();
        const icp::QueryReply reply = icp::query(authority);
        if (reply.connected) {
            if (reply.ok) {
                const auto dtos = convert_daemon_credentials(reply.credentials);
                g_ephemeral_icp_cache.put(dtos);
                append_deduplicated(out_items, dtos);
            } else if (!reply.error.empty()) {
                log_warning("iCloud Keychain daemon query failed: %s", reply.error.c_str());
            }
            SUCCEED();
        }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        append_deduplicated(out_items, load_icp_password_items_legacy_fallback());
#endif
        SUCCEED();
    }

    Error
    get_password_items_by_ids(
        const char* app_id,
        const std::vector<PasswordItemId>& ids,
        std::vector<PasswordItemDto>* out_items) override
    {
        VERIFY(libsecret::get_password_items(app_id, out_items));

        if (!out_items || ids.empty()) {
            SUCCEED();
        }

        std::vector<PasswordItemId> icp_ids;
        for (const auto& id : ids) {
            if (id.value >= kIcpPasswordIdBase) {
                icp_ids.push_back(id);
            }
        }
        if (icp_ids.empty()) {
            SUCCEED();
        }

        std::vector<PasswordItemDto> cached_hits;
        if (g_ephemeral_icp_cache.lookup_all(icp_ids, &cached_hits)) {
            append_deduplicated(out_items, cached_hits);
            SUCCEED();
        }

        icp::ensure_daemon_running();
        const icp::QueryReply reply = icp::list_all();
        if (reply.connected) {
            if (reply.ok) {
                append_deduplicated(out_items, convert_daemon_credentials(reply.credentials));
            } else if (!reply.error.empty()) {
                log_warning("iCloud Keychain daemon list_all failed: %s", reply.error.c_str());
            }
            SUCCEED();
        }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        append_deduplicated(out_items, load_icp_password_items_legacy_fallback());
#endif
        SUCCEED();
    }
};

LibsecretPasswordStorage g_libsecret_password_storage;

} // namespace

PasswordStorage*
app_password_storage()
{
    return &g_libsecret_password_storage;
}

void
invalidate_icp_password_cache()
{
    g_ephemeral_icp_cache.clear();
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    std::lock_guard<std::mutex> lock(g_legacy_icp_mutex);
    g_legacy_icp_loaded = false;
    g_legacy_icp_mtime = 0;
    g_legacy_icp_size = 0;
    g_legacy_icp_cached.clear();
#endif
}

bool
is_icp_password_id(PasswordItemId id)
{
    return id.value >= kIcpPasswordIdBase;
}

bool
is_icp_keychain_write_ready()
{
    if (!icp::ensure_daemon_running()) {
        return false;
    }
    const icp::Status st = icp::get_status();
    return st.connected && st.ok && st.logged_in && st.joined;
}

std::string
extract_icp_domain(const std::string& url_or_domain)
{
    size_t start = 0;
    while (start < url_or_domain.size() &&
           std::isspace(static_cast<unsigned char>(url_or_domain[start]))) {
        ++start;
    }
    size_t end = url_or_domain.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(url_or_domain[end - 1]))) {
        --end;
    }
    std::string s = url_or_domain.substr(start, end - start);
    if (s.empty()) {
        return "";
    }

    const size_t scheme_pos = s.find("://");
    if (scheme_pos != std::string::npos) {
        s = s.substr(scheme_pos + 3);
    }

    const size_t path_pos = s.find_first_of("/?#");
    if (path_pos != std::string::npos) {
        s.resize(path_pos);
    }

    const size_t at_pos = s.rfind('@');
    if (at_pos != std::string::npos) {
        s = s.substr(at_pos + 1);
    }

    if (!s.empty() && s.front() == '[') {
        const size_t close_bracket = s.find(']');
        if (close_bracket != std::string::npos) {
            s = s.substr(0, close_bracket + 1);
        }
    } else {
        const size_t colon_pos = s.find(':');
        if (colon_pos != std::string::npos) {
            s.resize(colon_pos);
        }
    }

    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    while (!s.empty() && s.back() == '.') {
        s.pop_back();
    }
    return s;
}

IcpWriteOutcome
save_password_to_icloud(
    const std::string& url,
    const std::string& username,
    const std::string& password,
    bool update_existing)
{
    if (!is_icp_keychain_write_ready()) {
        return IcpWriteOutcome{};
    }

    const std::string domain = extract_icp_domain(url);
    if (domain.empty() || password.empty()) {
        return IcpWriteOutcome{
            .handled = true,
            .ok = false,
            .already_exists = false,
            .existing_id = PasswordItemId(0),
            .error = "Domain and password are required to save to iCloud Keychain.",
        };
    }

    const icp::QueryReply existing_reply = icp::list_all();
    if (existing_reply.connected && existing_reply.ok) {
        for (const auto& cred : existing_reply.credentials) {
            if (!cred.group.empty()) {
                continue;
            }
            const std::string cred_domain =
                extract_icp_domain(cred.domain.empty() ? cred.url : cred.domain);
            if (cred_domain == domain && cred.username == username) {
                const PasswordItemId existing_id = make_icp_item_id(cred.url, cred.username);
                if (!update_existing) {
                    return IcpWriteOutcome{
                        .handled = true,
                        .ok = false,
                        .already_exists = true,
                        .existing_id = existing_id,
                        .error = "",
                    };
                }
                if (cred.record_uuid.empty()) {
                    return IcpWriteOutcome{
                        .handled = true,
                        .ok = false,
                        .already_exists = false,
                        .existing_id = PasswordItemId(0),
                        .error = "Existing iCloud password is missing its record UUID; sync iCloud Keychain first.",
                    };
                }
                const icp::PasswordWriteReply upd = icp::update_password(
                    cred.record_uuid,
                    cred.etag,
                    cred.domain.empty() ? domain : cred.domain,
                    cred.username,
                    password,
                    cred.title.empty() ? domain : cred.title);
                if (upd.ok) {
                    invalidate_icp_password_cache();
                    log_info("Updated existing iCloud Keychain password for domain=%s", domain.c_str());
                    return IcpWriteOutcome{
                        .handled = true,
                        .ok = true,
                        .already_exists = false,
                        .existing_id = PasswordItemId(0),
                        .error = "",
                    };
                }
                return IcpWriteOutcome{
                    .handled = true,
                    .ok = false,
                    .already_exists = false,
                    .existing_id = PasswordItemId(0),
                    .error = upd.error.empty() ? "Failed to update password in iCloud Keychain." : upd.error,
                };
            }
        }
    }

    const icp::PasswordWriteReply reply = icp::create_password(domain, username, password, domain);
    if (reply.ok) {
        invalidate_icp_password_cache();
        log_info("Saved new password to iCloud Keychain for domain=%s", domain.c_str());
        return IcpWriteOutcome{
            .handled = true,
            .ok = true,
            .already_exists = false,
            .existing_id = PasswordItemId(0),
            .error = "",
        };
    }
    return IcpWriteOutcome{
        .handled = true,
        .ok = false,
        .already_exists = false,
        .existing_id = PasswordItemId(0),
        .error = reply.error.empty() ? "Failed to save password to iCloud Keychain." : reply.error,
    };
}

IcpWriteOutcome
update_icloud_password(
    PasswordItemId id,
    const std::string& new_password)
{
    if (!is_icp_password_id(id)) {
        return IcpWriteOutcome{};
    }
    if (new_password.empty()) {
        return IcpWriteOutcome{
            .handled = true,
            .ok = false,
            .already_exists = false,
            .existing_id = PasswordItemId(0),
            .error = "New password cannot be empty.",
        };
    }
    if (!is_icp_keychain_write_ready()) {
        return IcpWriteOutcome{
            .handled = true,
            .ok = false,
            .already_exists = false,
            .existing_id = PasswordItemId(0),
            .error = "iCloud Keychain is not connected or signed in.",
        };
    }

    const icp::QueryReply existing_reply = icp::list_all();
    if (!existing_reply.connected || !existing_reply.ok) {
        return IcpWriteOutcome{
            .handled = true,
            .ok = false,
            .already_exists = false,
            .existing_id = PasswordItemId(0),
            .error = existing_reply.error.empty()
                ? "Could not load iCloud Keychain credentials."
                : existing_reply.error,
        };
    }

    for (const auto& cred : existing_reply.credentials) {
        if (make_icp_item_id(cred.url, cred.username) != id) {
            continue;
        }
        if (!cred.group.empty()) {
            return IcpWriteOutcome{
                .handled = true,
                .ok = false,
                .already_exists = false,
                .existing_id = PasswordItemId(0),
                .error = "Shared group passwords in iCloud Keychain are read-only.",
            };
        }
        if (cred.record_uuid.empty()) {
            return IcpWriteOutcome{
                .handled = true,
                .ok = false,
                .already_exists = false,
                .existing_id = PasswordItemId(0),
                .error = "This iCloud password is missing its record UUID; sync iCloud Keychain first.",
            };
        }

        const std::string domain = cred.domain.empty() ? extract_icp_domain(cred.url) : cred.domain;
        const std::string title = cred.title.empty() ? domain : cred.title;
        const icp::PasswordWriteReply upd = icp::update_password(
            cred.record_uuid,
            cred.etag,
            domain,
            cred.username,
            new_password,
            title);
        if (upd.ok) {
            invalidate_icp_password_cache();
            log_info("Updated iCloud Keychain password for domain=%s", domain.c_str());
            return IcpWriteOutcome{
                .handled = true,
                .ok = true,
                .already_exists = false,
                .existing_id = PasswordItemId(0),
                .error = "",
            };
        }
        return IcpWriteOutcome{
            .handled = true,
            .ok = false,
            .already_exists = false,
            .existing_id = PasswordItemId(0),
            .error = upd.error.empty() ? "Failed to update password in iCloud Keychain." : upd.error,
        };
    }

    return IcpWriteOutcome{
        .handled = true,
        .ok = false,
        .already_exists = false,
        .existing_id = PasswordItemId(0),
        .error = "Could not find matching credential in iCloud Keychain.",
    };
}

} // namespace orion
