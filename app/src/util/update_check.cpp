#include "util/update_check.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>

namespace cirrus::update_check {

namespace {

bool parse_non_negative_int(std::string_view s, int& out)
{
    if (s.empty()) {
        return false;
    }
    int64_t val = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        val = val * 10 + (c - '0');
        if (val > std::numeric_limits<int>::max()) {
            return false;
        }
    }
    out = static_cast<int>(val);
    return true;
}

std::vector<std::string_view> split_dots(std::string_view s)
{
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start <= s.size()) {
        const size_t dot = s.find('.', start);
        if (dot == std::string_view::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, dot - start));
        start = dot + 1;
    }
    return parts;
}

std::string to_lower_ascii(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

// Minimal, exception-free RFC 8259 JSON scanner tailored for GitHub Releases payloads.
class JsonScanner {
public:
    explicit JsonScanner(std::string_view input) : s_(input) {}

    void skip_ws()
    {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool eof() const { return pos_ >= s_.size(); }
    char peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }

    bool consume(char expected)
    {
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool parse_string(std::string& out)
    {
        skip_ws();
        if (peek() != '"') {
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    return false;
                }
                const char esc = s_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > s_.size()) {
                            return false;
                        }
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            const char h = s_[pos_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + (h - 'a'));
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + (h - 'A'));
                            else return false;
                        }
                        // Encode BMP code point as UTF-8 (skip lone surrogate halves cleanly).
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else if (cp < 0xD800 || cp > 0xDFFF) {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        out.push_back(esc);
                        break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_bool(bool& out)
    {
        skip_ws();
        if (s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = true;
            return true;
        }
        if (s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = false;
            return true;
        }
        return false;
    }

    bool skip_value(int depth = 0)
    {
        if (depth > 64) {
            return false;
        }
        skip_ws();
        if (eof()) {
            return false;
        }
        const char c = peek();
        if (c == '"') {
            std::string dummy;
            return parse_string(dummy);
        }
        if (c == '{') {
            ++pos_;
            if (consume('}')) {
                return true;
            }
            while (!eof()) {
                std::string key;
                if (!parse_string(key) || !consume(':') || !skip_value(depth + 1)) {
                    return false;
                }
                if (consume('}')) {
                    return true;
                }
                if (!consume(',')) {
                    return false;
                }
            }
            return false;
        }
        if (c == '[') {
            ++pos_;
            if (consume(']')) {
                return true;
            }
            while (!eof()) {
                if (!skip_value(depth + 1)) {
                    return false;
                }
                if (consume(']')) {
                    return true;
                }
                if (!consume(',')) {
                    return false;
                }
            }
            return false;
        }
        if (s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            return true;
        }
        if (s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            return true;
        }
        if (s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            return true;
        }
        // Number
        const size_t start = pos_;
        if (s_[pos_] == '-') {
            ++pos_;
        }
        while (pos_ < s_.size()) {
            const char nc = s_[pos_];
            if ((nc >= '0' && nc <= '9') || nc == '.' || nc == 'e' || nc == 'E' || nc == '+' || nc == '-') {
                ++pos_;
            } else {
                break;
            }
        }
        return pos_ > start;
    }

    bool parse_asset_object(ReleaseAsset& asset)
    {
        if (!consume('{')) {
            return false;
        }
        if (consume('}')) {
            return true;
        }
        while (!eof()) {
            std::string key;
            if (!parse_string(key) || !consume(':')) {
                return false;
            }
            if (key == "name") {
                if (!parse_string(asset.name)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "browser_download_url") {
                if (!parse_string(asset.download_url)) {
                    if (!skip_value()) return false;
                }
            } else {
                if (!skip_value()) {
                    return false;
                }
            }
            if (consume('}')) {
                return true;
            }
            if (!consume(',')) {
                return false;
            }
        }
        return false;
    }

    bool parse_assets_array(std::vector<ReleaseAsset>& assets)
    {
        if (!consume('[')) {
            return false;
        }
        if (consume(']')) {
            return true;
        }
        while (!eof()) {
            ReleaseAsset asset;
            if (!parse_asset_object(asset)) {
                return false;
            }
            if (!asset.name.empty() && !asset.download_url.empty()) {
                assets.push_back(std::move(asset));
            }
            if (consume(']')) {
                return true;
            }
            if (!consume(',')) {
                return false;
            }
        }
        return false;
    }

    bool parse_release_object(ReleaseInfo& rel)
    {
        if (!consume('{')) {
            return false;
        }
        if (consume('}')) {
            return true;
        }
        while (!eof()) {
            std::string key;
            if (!parse_string(key) || !consume(':')) {
                return false;
            }
            if (key == "tag_name") {
                if (!parse_string(rel.tag_name)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "name") {
                if (!parse_string(rel.name)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "body") {
                if (!parse_string(rel.body)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "html_url") {
                if (!parse_string(rel.html_url)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "prerelease") {
                if (!parse_bool(rel.prerelease)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "draft") {
                if (!parse_bool(rel.draft)) {
                    if (!skip_value()) return false;
                }
            } else if (key == "assets") {
                if (!parse_assets_array(rel.assets)) {
                    return false;
                }
            } else {
                if (!skip_value()) {
                    return false;
                }
            }
            if (consume('}')) {
                break;
            }
            if (!consume(',')) {
                return false;
            }
        }

        if (!rel.tag_name.empty()) {
            rel.version = (rel.tag_name[0] == 'v' || rel.tag_name[0] == 'V')
                ? rel.tag_name.substr(1)
                : rel.tag_name;
        }
        return true;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
};

} // namespace

SemVer parse_semver(std::string_view input)
{
    SemVer result;
    // Trim surrounding ASCII whitespace
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.front()))) {
        input.remove_prefix(1);
    }
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.back()))) {
        input.remove_suffix(1);
    }
    if (input.empty()) {
        return result;
    }
    if (input.front() == 'v' || input.front() == 'V') {
        input.remove_prefix(1);
    }

    // Strip +build metadata
    const size_t plus_pos = input.find('+');
    if (plus_pos != std::string_view::npos) {
        input = input.substr(0, plus_pos);
    }

    // Split optional -prerelease
    std::string_view core = input;
    const size_t dash_pos = input.find('-');
    if (dash_pos != std::string_view::npos) {
        core = input.substr(0, dash_pos);
        result.prerelease = std::string(input.substr(dash_pos + 1));
    }

    const auto parts = split_dots(core);
    if (parts.empty() || parts.size() > 3) {
        return result;
    }
    if (!parse_non_negative_int(parts[0], result.major)) {
        return result;
    }
    if (parts.size() >= 2 && !parse_non_negative_int(parts[1], result.minor)) {
        return result;
    }
    if (parts.size() >= 3 && !parse_non_negative_int(parts[2], result.patch)) {
        return result;
    }
    result.valid = true;
    return result;
}

int compare_semver(const SemVer& a, const SemVer& b)
{
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;

    const bool a_pre = !a.prerelease.empty();
    const bool b_pre = !b.prerelease.empty();
    if (!a_pre && !b_pre) return 0;
    if (!a_pre && b_pre) return 1;  // Release > prerelease
    if (a_pre && !b_pre) return -1;

    const auto a_parts = split_dots(a.prerelease);
    const auto b_parts = split_dots(b.prerelease);
    const size_t n = std::min(a_parts.size(), b_parts.size());
    for (size_t i = 0; i < n; ++i) {
        if (a_parts[i] == b_parts[i]) {
            continue;
        }
        int ai = 0;
        int bi = 0;
        const bool a_num = parse_non_negative_int(a_parts[i], ai);
        const bool b_num = parse_non_negative_int(b_parts[i], bi);
        if (a_num && b_num) {
            return (ai < bi) ? -1 : 1;
        }
        if (a_num != b_num) {
            return a_num ? -1 : 1; // Numeric identifiers have lower precedence
        }
        return (a_parts[i] < b_parts[i]) ? -1 : 1;
    }
    if (a_parts.size() == b_parts.size()) return 0;
    return (a_parts.size() < b_parts.size()) ? -1 : 1;
}

bool is_newer_version(std::string_view current_version, std::string_view candidate_version)
{
    const SemVer cur = parse_semver(current_version);
    const SemVer cand = parse_semver(candidate_version);
    if (!cur.valid || !cand.valid) {
        return false;
    }
    return compare_semver(cand, cur) > 0;
}

std::optional<ReleaseInfo> parse_latest_github_release(
    std::string_view json, bool include_prereleases)
{
    JsonScanner scanner(json);
    scanner.skip_ws();

    std::vector<ReleaseInfo> candidates;
    if (scanner.peek() == '[') {
        scanner.consume('[');
        if (!scanner.consume(']')) {
            while (!scanner.eof()) {
                ReleaseInfo rel;
                if (!scanner.parse_release_object(rel)) {
                    break;
                }
                candidates.push_back(std::move(rel));
                if (scanner.consume(']')) {
                    break;
                }
                if (!scanner.consume(',')) {
                    break;
                }
            }
        }
    } else if (scanner.peek() == '{') {
        ReleaseInfo rel;
        if (scanner.parse_release_object(rel)) {
            candidates.push_back(std::move(rel));
        }
    } else {
        return std::nullopt;
    }

    std::optional<ReleaseInfo> best;
    SemVer best_ver;
    for (auto& rel : candidates) {
        if (rel.draft) {
            continue;
        }
        if (rel.prerelease && !include_prereleases) {
            continue;
        }
        const SemVer ver = parse_semver(rel.tag_name);
        if (!ver.valid) {
            continue;
        }
        if (!best.has_value() || compare_semver(ver, best_ver) > 0) {
            best = std::move(rel);
            best_ver = ver;
        }
    }
    return best;
}

std::string select_best_download_url(
    const ReleaseInfo& release, std::string_view arch, bool prefer_flatpak)
{
    const std::string arch_lower = to_lower_ascii(arch);
    const std::string alt_arch = (arch_lower == "arm64") ? "aarch64"
                                : (arch_lower == "aarch64") ? "arm64"
                                : (arch_lower == "x86_64") ? "amd64"
                                : "";

    auto matches_arch = [&](const std::string& lower_name) {
        if (arch_lower.empty()) {
            return true;
        }
        if (lower_name.find(arch_lower) != std::string::npos) {
            return true;
        }
        return !alt_arch.empty() && lower_name.find(alt_arch) != std::string::npos;
    };

    const char* primary_ext = prefer_flatpak ? ".flatpak" : ".tar.gz";
    const char* fallback_ext = prefer_flatpak ? ".tar.gz" : ".flatpak";

    auto find_matching = [&](const char* ext) -> std::string {
        for (const auto& asset : release.assets) {
            const std::string lower = to_lower_ascii(asset.name);
            if (lower.ends_with(ext) && matches_arch(lower)) {
                return asset.download_url;
            }
        }
        return {};
    };

    if (auto url = find_matching(primary_ext); !url.empty()) {
        return url;
    }
    if (auto url = find_matching(fallback_ext); !url.empty()) {
        return url;
    }
    if (!release.html_url.empty()) {
        return release.html_url;
    }
    return kGithubReleasesPageUrl;
}

const char* current_arch_name()
{
#if defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#else
    return "";
#endif
}

} // namespace cirrus::update_check
