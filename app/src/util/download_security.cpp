#include <glib.h>
#include <glib/gstdio.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/stat.h>
#endif

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include <common/src/defer.h>
#include <common/src/log.h>

#include "downloads_util.h"

namespace orion {

namespace {

size_t
utf8_safe_prefix_len(std::string_view s, size_t max_bytes)
{
    if (s.size() <= max_bytes) {
        return s.size();
    }
    size_t len = max_bytes;
    // If the first dropped byte is a UTF-8 continuation byte (10xxxxxx),
    // back up to the lead byte so we don't split a multibyte sequence.
    if ((static_cast<unsigned char>(s[len]) & 0xC0) == 0x80) {
        while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80) {
            --len;
        }
    }
    return len;
}

#ifndef _WIN32
bool
is_disallowed_ipv4(uint32_t host_order_ip)
{
    const uint8_t b0 = static_cast<uint8_t>((host_order_ip >> 24) & 0xFF);
    const uint8_t b1 = static_cast<uint8_t>((host_order_ip >> 16) & 0xFF);
    // Reject 0.0.0.0/8 (unspecified), 127.0.0.0/8 (loopback), 169.254.0.0/16 (link-local / cloud metadata)
    return b0 == 0 || b0 == 127 || (b0 == 169 && b1 == 254);
}
#endif

} // namespace

std::string
sanitize_download_filename(std::string_view raw)
{
    std::string cleaned;
    cleaned.reserve(raw.size());
    for (char c : raw) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7f) {
            continue;
        }
        cleaned.push_back(c == '\\' ? '/' : c);
    }

    while (!cleaned.empty() && cleaned.back() == '/') {
        cleaned.pop_back();
    }

    const size_t last_slash = cleaned.rfind('/');
    std::string name = (last_slash == std::string::npos)
        ? std::move(cleaned)
        : cleaned.substr(last_slash + 1);

    size_t leading_dots = 0;
    while (leading_dots < name.size() && name[leading_dots] == '.') {
        ++leading_dots;
    }
    if (leading_dots > 0) {
        name.erase(0, leading_dots);
    }

    if (name.empty() || name == "." || name == "..") {
        return "download";
    }

    constexpr size_t kMaxFilenameBytes = 200;
    if (name.size() > kMaxFilenameBytes) {
        const size_t dot = name.rfind('.');
        if (dot != std::string::npos && dot > 0 && (name.size() - dot) <= 32) {
            const std::string ext = name.substr(dot);
            const size_t stem_max = kMaxFilenameBytes - ext.size();
            const size_t stem_len = utf8_safe_prefix_len(std::string_view(name).substr(0, dot), stem_max);
            if (stem_len == 0) {
                name = "download" + ext;
            } else {
                name = name.substr(0, stem_len) + ext;
            }
        } else {
            const size_t trimmed_len = utf8_safe_prefix_len(name, kMaxFilenameBytes);
            if (trimmed_len == 0) {
                return "download";
            }
            name.resize(trimmed_len);
        }
    }

    if (name.empty() || name == "." || name == "..") {
        return "download";
    }

    return name;
}

bool
is_download_target_contained(const std::filesystem::path& base_dir, const std::filesystem::path& candidate)
{
    if (base_dir.empty() || candidate.empty()) {
        return false;
    }

    std::error_code ec;
    const auto sym_status = std::filesystem::symlink_status(candidate, ec);
    if (std::filesystem::is_symlink(sym_status)) {
        return false;
    }
    ec.clear();

    std::filesystem::path canon_base = std::filesystem::weakly_canonical(base_dir, ec);
    if (ec || canon_base.empty()) {
        return false;
    }
    if (!canon_base.has_filename() && canon_base != canon_base.root_path()) {
        canon_base = canon_base.parent_path();
    }

    const std::filesystem::path canon_candidate = std::filesystem::weakly_canonical(candidate, ec);
    if (ec || canon_candidate.empty() || !canon_candidate.has_filename()) {
        return false;
    }

    return canon_candidate != canon_base && canon_candidate.parent_path() == canon_base;
}

bool
is_allowed_filter_list_url(std::string_view url)
{
    if (url.empty()) {
        return false;
    }
    for (char c : url) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7f) {
            return false;
        }
    }

    std::string url_str(url);
    GError* err = nullptr;
    GUri* parsed = g_uri_parse(url_str.c_str(), G_URI_FLAGS_NONE, &err);
    if (!parsed) {
        g_clear_error(&err);
        return false;
    }
    defer([parsed] { g_uri_unref(parsed); });

    const char* scheme = g_uri_get_scheme(parsed);
    if (!scheme || (g_ascii_strcasecmp(scheme, "http") != 0 && g_ascii_strcasecmp(scheme, "https") != 0)) {
        return false;
    }

    const char* raw_host = g_uri_get_host(parsed);
    if (!raw_host || raw_host[0] == '\0') {
        return false;
    }

    std::string host(raw_host);
    while (!host.empty() && host.back() == '.') {
        host.pop_back();
    }
    if (host.empty()) {
        return false;
    }
    for (char& ch : host) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isspace(uc) || uc < 0x20 || uc == 0x7f) {
            return false;
        }
        ch = static_cast<char>(std::tolower(uc));
    }

    if (host == "localhost"
        || (host.size() > 10 && host.compare(host.size() - 10, 10, ".localhost") == 0)) {
        return false;
    }

#ifndef _WIN32
    struct in_addr in4{};
    if (inet_aton(host.c_str(), &in4) != 0) {
        if (is_disallowed_ipv4(ntohl(in4.s_addr))) {
            return false;
        }
    }

    std::string host_v6 = host;
    if (const size_t pct = host_v6.find('%'); pct != std::string::npos) {
        host_v6.resize(pct);
    }
    struct in6_addr in6{};
    if (inet_pton(AF_INET6, host_v6.c_str(), &in6) == 1) {
        if (IN6_IS_ADDR_UNSPECIFIED(&in6)
            || IN6_IS_ADDR_LOOPBACK(&in6)
            || IN6_IS_ADDR_LINKLOCAL(&in6)) {
            return false;
        }
        if (IN6_IS_ADDR_V4MAPPED(&in6) || IN6_IS_ADDR_V4COMPAT(&in6)) {
            const uint32_t mapped_ip =
                (static_cast<uint32_t>(in6.s6_addr[12]) << 24)
                | (static_cast<uint32_t>(in6.s6_addr[13]) << 16)
                | (static_cast<uint32_t>(in6.s6_addr[14]) << 8)
                | static_cast<uint32_t>(in6.s6_addr[15]);
            if (is_disallowed_ipv4(mapped_ip)) {
                return false;
            }
        }
    }
#endif

    return true;
}

std::filesystem::path
get_private_temp_dir()
{
    const char* cache_dir = g_get_user_cache_dir();
    std::filesystem::path dir = (cache_dir && cache_dir[0] != '\0')
        ? (std::filesystem::path(cache_dir) / APPLICATION_COMMAND / "tmp")
        : (std::filesystem::path(g_get_tmp_dir()) / (std::string(APPLICATION_COMMAND) + "-tmp"));

    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
#ifndef _WIN32
    if (!ec && chmod(dir.c_str(), 0700) != 0) {
        orion::log_warning("failed to set 0700 permissions on temp dir \"%s\": %s",
            dir.c_str(), g_strerror(errno));
    }
#endif
    return dir;
}

} // namespace orion
