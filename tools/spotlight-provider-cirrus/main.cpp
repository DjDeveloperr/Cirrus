// Native Spotlight Provider API v1 binary for Cirrus Browser.
// Zero external dependencies beyond C++20 stdlib + libsqlite3.
// Reads one JSON v1 request line from stdin, queries Cirrus's live SQLite
// profiles.db in read-only mode (never blocking or locking the browser),
// and writes one JSON v1 response line to stdout.

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// ============================================================================
// Minimal Spec-Compliant JSON Value, Parser & Escaper
// ============================================================================

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double n = 0.0;
    int64_t i = 0;
    bool is_int = false;
    std::string s;
    std::vector<JsonValue> arr;
    std::map<std::string, JsonValue> obj;

    const JsonValue* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }

    std::string as_string(const std::string& fallback = "") const {
        return type == Type::String ? s : fallback;
    }

    bool as_bool(bool fallback = false) const {
        return type == Type::Bool ? b : fallback;
    }

    int64_t as_int(int64_t fallback = 0) const {
        if (type == Type::Number) return is_int ? i : static_cast<int64_t>(n);
        if (type == Type::String) {
            try { return std::stoll(s); } catch (...) { return fallback; }
        }
        return fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : in_(input) {}

    std::optional<JsonValue> parse() {
        skip_ws();
        auto val = parse_value();
        if (!val) return std::nullopt;
        return val;
    }

private:
    std::string_view in_;
    size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < in_.size() &&
               (in_[pos_] == ' ' || in_[pos_] == '\t' || in_[pos_] == '\r' || in_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool consume(char c) {
        skip_ws();
        if (pos_ < in_.size() && in_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    std::optional<JsonValue> parse_value() {
        skip_ws();
        if (pos_ >= in_.size()) return std::nullopt;
        char c = in_[pos_];
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if (c == '"') return parse_string_val();
        if (c == 't' && in_.substr(pos_, 4) == "true") {
            pos_ += 4;
            JsonValue v;
            v.type = JsonValue::Type::Bool;
            v.b = true;
            return v;
        }
        if (c == 'f' && in_.substr(pos_, 5) == "false") {
            pos_ += 5;
            JsonValue v;
            v.type = JsonValue::Type::Bool;
            v.b = false;
            return v;
        }
        if (c == 'n' && in_.substr(pos_, 4) == "null") {
            pos_ += 4;
            return JsonValue{};
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        return std::nullopt;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::optional<uint16_t> parse_hex4() {
        if (pos_ + 4 > in_.size()) return std::nullopt;
        uint16_t val = 0;
        for (int k = 0; k < 4; ++k) {
            char c = in_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint16_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint16_t>(10 + (c - 'A'));
            else return std::nullopt;
        }
        return val;
    }

    std::optional<std::string> parse_string() {
        skip_ws();
        if (pos_ >= in_.size() || in_[pos_] != '"') return std::nullopt;
        ++pos_;
        std::string out;
        while (pos_ < in_.size()) {
            char c = in_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (pos_ >= in_.size()) return std::nullopt;
                char esc = in_[pos_++];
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
                        auto u1 = parse_hex4();
                        if (!u1) return std::nullopt;
                        uint32_t cp = *u1;
                        if (cp >= 0xD800 && cp <= 0xDBFF &&
                            pos_ + 2 <= in_.size() && in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            auto u2 = parse_hex4();
                            if (!u2) return std::nullopt;
                            if (*u2 >= 0xDC00 && *u2 <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (*u2 - 0xDC00));
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parse_string_val() {
        auto s = parse_string();
        if (!s) return std::nullopt;
        JsonValue v;
        v.type = JsonValue::Type::String;
        v.s = std::move(*s);
        return v;
    }

    std::optional<JsonValue> parse_number() {
        size_t start = pos_;
        if (in_[pos_] == '-') ++pos_;
        bool has_float = false;
        while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        if (pos_ < in_.size() && in_[pos_] == '.') {
            has_float = true;
            ++pos_;
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            has_float = true;
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        std::string token(in_.substr(start, pos_ - start));
        JsonValue v;
        v.type = JsonValue::Type::Number;
        try {
            if (!has_float) {
                v.i = std::stoll(token);
                v.n = static_cast<double>(v.i);
                v.is_int = true;
            } else {
                v.n = std::stod(token);
                v.i = static_cast<int64_t>(v.n);
                v.is_int = false;
            }
        } catch (...) {
            return std::nullopt;
        }
        return v;
    }

    std::optional<JsonValue> parse_array() {
        ++pos_; // '['
        JsonValue v;
        v.type = JsonValue::Type::Array;
        if (consume(']')) return v;
        while (true) {
            auto elem = parse_value();
            if (!elem) return std::nullopt;
            v.arr.push_back(std::move(*elem));
            if (consume(']')) return v;
            if (!consume(',')) return std::nullopt;
        }
    }

    std::optional<JsonValue> parse_object() {
        ++pos_; // '{'
        JsonValue v;
        v.type = JsonValue::Type::Object;
        if (consume('}')) return v;
        while (true) {
            auto key = parse_string();
            if (!key) return std::nullopt;
            if (!consume(':')) return std::nullopt;
            auto val = parse_value();
            if (!val) return std::nullopt;
            v.obj[std::move(*key)] = std::move(*val);
            if (consume('}')) return v;
            if (!consume(',')) return std::nullopt;
        }
    }
};

std::string json_quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

// ============================================================================
// String, URL & Scoring Helpers
// ============================================================================

std::string trim(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::vector<std::string> split_tokens(const std::string& lower_query) {
    std::vector<std::string> tokens;
    size_t i = 0;
    while (i < lower_query.size()) {
        while (i < lower_query.size() && std::isspace(static_cast<unsigned char>(lower_query[i]))) ++i;
        size_t start = i;
        while (i < lower_query.size() && !std::isspace(static_cast<unsigned char>(lower_query[i]))) ++i;
        if (i > start) tokens.push_back(lower_query.substr(start, i - start));
    }
    return tokens;
}

std::string extract_host(std::string_view url) {
    auto scheme = url.find("://");
    size_t start = (scheme == std::string_view::npos) ? 0 : scheme + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string_view auth = (end == std::string_view::npos) ? url.substr(start) : url.substr(start, end - start);
    auto at = auth.rfind('@');
    if (at != std::string_view::npos) auth = auth.substr(at + 1);
    std::string host(auth);
    if (host.rfind("www.", 0) == 0 && host.size() > 4) host = host.substr(4);
    return host;
}

std::string normalize_url_key(std::string_view url) {
    std::string s = to_lower_ascii(trim(url));
    if (s.rfind("https://", 0) == 0) s = s.substr(8);
    else if (s.rfind("http://", 0) == 0) s = s.substr(7);
    if (s.rfind("www.", 0) == 0) s = s.substr(4);
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::string pretty_url(std::string_view url) {
    std::string s(url);
    if (s.rfind("https://", 0) == 0) s = s.substr(8);
    else if (s.rfind("http://", 0) == 0) s = s.substr(7);
    if (s.rfind("www.", 0) == 0) s = s.substr(4);
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    if (s.size() > 84) s = s.substr(0, 81) + "...";
    return s;
}

std::string truncate_utf8(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "...";
}

bool is_internal_url(std::string_view url) {
    return url.empty() ||
           url.rfind("about:", 0) == 0 ||
           url.rfind("orion://", 0) == 0 ||
           url.rfind("cirrus://", 0) == 0 ||
           url.rfind("data:", 0) == 0;
}

std::string url_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

bool looks_like_url(std::string_view q, std::string& resolved_url) {
    if (q.empty()) return false;
    for (unsigned char c : q) {
        if (std::isspace(c)) return false;
    }
    std::string lower = to_lower_ascii(q);
    if (lower.rfind("http://", 0) == 0 || lower.rfind("https://", 0) == 0) {
        resolved_url = std::string(q);
        return true;
    }
    if (lower == "localhost" || lower.rfind("localhost:", 0) == 0 || lower.rfind("localhost/", 0) == 0 ||
        lower.rfind("127.0.0.1", 0) == 0) {
        resolved_url = "http://" + std::string(q);
        return true;
    }
    auto dot = q.find('.');
    if (dot != std::string_view::npos && dot > 0 && dot + 2 < q.size()) {
        auto slash = q.find('/');
        std::string_view host = (slash == std::string_view::npos) ? q : q.substr(0, slash);
        auto last_dot = host.rfind('.');
        if (last_dot != std::string_view::npos && last_dot + 2 <= host.size()) {
            std::string_view tld = host.substr(last_dot + 1);
            auto colon = tld.find(':');
            if (colon != std::string_view::npos) tld = tld.substr(0, colon);
            bool alpha_tld = tld.size() >= 2 && tld.size() <= 12;
            for (unsigned char c : tld) {
                if (!std::isalpha(c)) { alpha_tld = false; break; }
            }
            if (alpha_tld) {
                resolved_url = "https://" + std::string(q);
                return true;
            }
        }
    }
    return false;
}

bool is_word_boundary(const std::string& hay, size_t pos) {
    if (pos == 0) return true;
    unsigned char prev = static_cast<unsigned char>(hay[pos - 1]);
    return !std::isalnum(prev);
}

bool fuzzy_subsequence(const std::string& needle, const std::string& hay) {
    if (needle.size() < 3) return false;
    size_t ni = 0;
    for (size_t hi = 0; hi < hay.size() && ni < needle.size(); ++hi) {
        if (hay[hi] == needle[ni]) ++ni;
    }
    return ni == needle.size();
}

// Returns match bonus >= 0 if matched, or -1.0 if no match.
double match_score(const std::vector<std::string>& tokens,
                   const std::string& full_lower_query,
                   const std::string& title_lower,
                   const std::string& url_lower,
                   const std::string& host_lower,
                   const std::string& keyword_lower = "") {
    if (tokens.empty()) return 0.0;

    if (!keyword_lower.empty() && keyword_lower == full_lower_query) {
        return 300.0;
    }

    double total = 0.0;
    for (const auto& tok : tokens) {
        double best = -1.0;

        if (!host_lower.empty()) {
            if (host_lower == tok) best = std::max(best, 220.0);
            else if (host_lower.rfind(tok, 0) == 0) best = std::max(best, 170.0);
            else {
                auto p = host_lower.find(tok);
                if (p != std::string::npos) {
                    best = std::max(best, is_word_boundary(host_lower, p) ? 130.0 : 85.0);
                }
            }
        }

        if (!title_lower.empty()) {
            if (title_lower == tok) best = std::max(best, 230.0);
            else if (title_lower.rfind(tok, 0) == 0) best = std::max(best, 185.0);
            else {
                auto p = title_lower.find(tok);
                if (p != std::string::npos) {
                    best = std::max(best, is_word_boundary(title_lower, p) ? 140.0 : 95.0);
                }
            }
        }

        if (!url_lower.empty()) {
            auto p = url_lower.find(tok);
            if (p != std::string::npos) {
                best = std::max(best, is_word_boundary(url_lower, p) ? 75.0 : 50.0);
            }
        }

        if (best < 0.0 && tokens.size() == 1 && tok.size() >= 3) {
            if (fuzzy_subsequence(tok, title_lower) || fuzzy_subsequence(tok, host_lower)) {
                best = 28.0;
            }
        }

        if (best < 0.0) return -1.0;
        total += best;
    }

    // Phrase bonus when the full query appears contiguously.
    if (tokens.size() > 1) {
        if (title_lower.find(full_lower_query) != std::string::npos) total += 60.0;
        else if (url_lower.find(full_lower_query) != std::string::npos) total += 35.0;
    }

    return total / static_cast<double>(tokens.size());
}

// ============================================================================
// Cirrus Database Queries (Read-Only, Non-Blocking)
// ============================================================================

struct TabRow {
    int64_t id = 0;
    int64_t window_id = 0;
    std::string title;
    std::string uri;
    bool is_pinned = false;
    bool is_suspended = false;
    bool is_active = false;
    bool is_in_selected_window = false;
};

struct BookmarkRow {
    int64_t id = 0;
    std::string name;
    std::string address;
    std::string keyword;
    int folder_type = 0; // 1 = Bookmarks Bar, 2 = Favorites
    std::string folder_name;
};

struct HistoryRow {
    int64_t id = 0;
    int64_t visited_at = 0;
    std::string website;
    std::string address;
};

std::string col_text(sqlite3_stmt* stmt, int idx) {
    const unsigned char* txt = sqlite3_column_text(stmt, idx);
    return txt ? reinterpret_cast<const char*>(txt) : "";
}

std::filesystem::path resolve_profiles_db_path() {
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / "cirrus" / "profiles.db";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".local" / "share" / "cirrus" / "profiles.db";
    }
    return {};
}

struct CirrusDb {
    sqlite3* db = nullptr;
    int64_t default_profile_id = 1;
    int64_t selected_window_id = 0;

    bool open_readonly() {
        auto path = resolve_profiles_db_path();
        if (path.empty() || !std::filesystem::exists(path)) return false;

        int rc = sqlite3_open_v2(
            path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
        if (rc != SQLITE_OK || !db) {
            if (db) { sqlite3_close(db); db = nullptr; }
            return false;
        }
        sqlite3_busy_timeout(db, 250);
        sqlite3_exec(db, "PRAGMA query_only = ON;", nullptr, nullptr, nullptr);

        // Fetch default profile id and selected_window_id.
        sqlite3_stmt* stmt = nullptr;
        const char* sql =
            "SELECT id, COALESCE(selected_window_id, 0) FROM profiles "
            "ORDER BY is_default DESC, id ASC LIMIT 1;";
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                default_profile_id = sqlite3_column_int64(stmt, 0);
                selected_window_id = sqlite3_column_int64(stmt, 1);
            }
            sqlite3_finalize(stmt);
        }
        return true;
    }

    ~CirrusDb() {
        if (db) sqlite3_close(db);
    }

    std::vector<TabRow> load_open_tabs() const {
        std::vector<TabRow> tabs;
        if (!db) return tabs;

        const char* sql =
            "SELECT t.id, t.window_id, t.name, t.uri, t.is_pinned, t.is_suspended, "
            "       CASE WHEN COALESCE(w.selected_tab_id, 0) = t.id THEN 1 ELSE 0 END AS is_active, "
            "       CASE WHEN w.id = ? THEN 1 ELSE 0 END AS is_sel_win "
            "FROM tabs t "
            "JOIN windows w ON w.id = t.window_id "
            "WHERE w.profile_id = ? AND w.is_private = 0 AND w.has_ui_window = 1 "
            "ORDER BY is_sel_win DESC, is_active DESC, t.is_pinned DESC, w.seq_num ASC, t.seq_num ASC;";

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) return tabs;
        sqlite3_bind_int64(stmt, 1, selected_window_id);
        sqlite3_bind_int64(stmt, 2, default_profile_id);

        while (sqlite3_step(stmt) == SQLITE_ROW) {
            TabRow r;
            r.id = sqlite3_column_int64(stmt, 0);
            r.window_id = sqlite3_column_int64(stmt, 1);
            r.title = col_text(stmt, 2);
            r.uri = col_text(stmt, 3);
            r.is_pinned = sqlite3_column_int(stmt, 4) != 0;
            r.is_suspended = sqlite3_column_int(stmt, 5) != 0;
            r.is_active = sqlite3_column_int(stmt, 6) != 0;
            r.is_in_selected_window = sqlite3_column_int(stmt, 7) != 0;
            tabs.push_back(std::move(r));
        }
        sqlite3_finalize(stmt);
        return tabs;
    }

    std::vector<BookmarkRow> load_bookmarks() const {
        std::vector<BookmarkRow> out;
        if (!db) return out;

        const char* sql =
            "SELECT b.id, b.name, b.address, COALESCE(b.invocation_keyword, ''), "
            "       COALESCE(f.type, 0), COALESCE(f.name, '') "
            "FROM bookmarks b "
            "LEFT JOIN bookmark_folders f ON f.id = b.parent_folder_id "
            "WHERE b.profile_id = ? "
            "ORDER BY CASE WHEN COALESCE(f.type, 0) = 2 THEN 0 ELSE 1 END, b.seq_num ASC;";

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) return out;
        sqlite3_bind_int64(stmt, 1, default_profile_id);

        while (sqlite3_step(stmt) == SQLITE_ROW) {
            BookmarkRow r;
            r.id = sqlite3_column_int64(stmt, 0);
            r.name = col_text(stmt, 1);
            r.address = col_text(stmt, 2);
            r.keyword = col_text(stmt, 3);
            r.folder_type = sqlite3_column_int(stmt, 4);
            r.folder_name = col_text(stmt, 5);
            if (!r.address.empty()) out.push_back(std::move(r));
        }
        sqlite3_finalize(stmt);
        return out;
    }

    std::vector<HistoryRow> load_recent_history(int max_rows = 800) const {
        std::vector<HistoryRow> out;
        if (!db) return out;

        const char* sql =
            "SELECT id, visited_at, website, address "
            "FROM history_entries "
            "WHERE profile_id = ? "
            "ORDER BY visited_at DESC "
            "LIMIT ?;";

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) return out;
        sqlite3_bind_int64(stmt, 1, default_profile_id);
        sqlite3_bind_int(stmt, 2, max_rows);

        std::unordered_set<std::string> seen;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            HistoryRow r;
            r.id = sqlite3_column_int64(stmt, 0);
            r.visited_at = sqlite3_column_int64(stmt, 1);
            r.website = col_text(stmt, 2);
            r.address = col_text(stmt, 3);
            if (is_internal_url(r.address)) continue;
            std::string key = normalize_url_key(r.address);
            if (key.empty() || !seen.insert(key).second) continue;
            out.push_back(std::move(r));
        }
        sqlite3_finalize(stmt);
        return out;
    }
};

// ============================================================================
// Detached Process Spawning (Cleanly hands off to Cirrus without polluting stdout)
// ============================================================================

void spawn_cirrus_detached(const std::vector<std::string>& extra_args) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        // Reap intermediate child immediately (double-fork guarantees zero zombies).
        int status = 0;
        (void)waitpid(pid, &status, 0);
        return;
    }

    (void)setsid();
    pid_t pid2 = fork();
    if (pid2 != 0) _exit(0);

    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) close(devnull);
    }

    std::vector<std::string> candidates;
    candidates.emplace_back("cirrus");
    if (const char* home = std::getenv("HOME"); home && *home) {
        candidates.emplace_back(std::string(home) + "/.local/bin/cirrus");
    }
    candidates.emplace_back("/usr/local/bin/cirrus");
    candidates.emplace_back("/usr/bin/cirrus");

    for (const auto& bin : candidates) {
        std::vector<char*> argv;
        argv.reserve(extra_args.size() + 2);
        argv.push_back(const_cast<char*>(bin.c_str()));
        for (const auto& a : extra_args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        execvp(bin.c_str(), argv.data());
    }
    _exit(127);
}

// ============================================================================
// Response Serialization Helpers
// ============================================================================

struct ActionSpec {
    std::string kind;
    std::string action_id;
    std::string value;
    std::string payload_json; // raw JSON object string if non-empty
    std::string toast;
    bool keep_open = false;
    bool refresh = false;
};

struct ItemSpec {
    std::string id;
    std::string title;
    std::string subtitle;
    std::string hint;
    std::string category;
    double score = 500.0;
    std::string icon_kind = "glyph";
    std::string icon_value = "web";
    ActionSpec action;
    std::optional<ActionSpec> secondary_action;
};

void write_action_json(std::ostringstream& os, const ActionSpec& a) {
    os << "{\"kind\":" << json_quote(a.kind);
    if (!a.action_id.empty()) os << ",\"action_id\":" << json_quote(a.action_id);
    if (!a.value.empty()) os << ",\"value\":" << json_quote(a.value);
    if (!a.payload_json.empty()) os << ",\"payload\":" << a.payload_json;
    if (!a.toast.empty()) os << ",\"toast\":" << json_quote(a.toast);
    if (a.keep_open) os << ",\"keep_open\":true";
    if (a.refresh) os << ",\"refresh\":true";
    os << "}";
}

std::string build_hero_json(const std::vector<TabRow>& tabs) {
    // Prefer an active tab in the selected window, then any active tab, then the first real tab.
    const TabRow* active = nullptr;
    for (const auto& t : tabs) {
        if (t.is_active && t.is_in_selected_window) { active = &t; break; }
    }
    if (!active) {
        for (const auto& t : tabs) {
            if (t.is_active) { active = &t; break; }
        }
    }
    if (!active && !tabs.empty()) {
        for (const auto& t : tabs) {
            if (!is_internal_url(t.uri)) { active = &t; break; }
        }
        if (!active) active = &tabs.front();
    }

    std::ostringstream os;
    if (!active) {
        os << "{\"kind\":\"status\""
           << ",\"title\":\"Cirrus Browser\""
           << ",\"subtitle\":\"Open a new tab or search bookmarks & history\""
           << ",\"badge\":\"Ready\""
           << ",\"meta\":\"New Tab\""
           << ",\"icon\":{\"kind\":\"desktop\",\"value\":\"com.cirrus.Browser\"}"
           << ",\"accent\":\"#0a84ff\""
           << ",\"action\":{\"kind\":\"provider\",\"action_id\":\"new_tab\",\"payload\":{},\"toast\":\"Opened Cirrus\"}"
           << "}";
        return os.str();
    }

    std::string title = active->title.empty() ? extract_host(active->uri) : active->title;
    if (title.empty() || is_internal_url(active->uri)) title = "Start Page";
    std::string host = is_internal_url(active->uri) ? "Start Page" : extract_host(active->uri);
    std::string subtitle = host.empty() ? "Cirrus Browser" : (host + " · Cirrus");
    std::string badge = std::to_string(tabs.size()) + (tabs.size() == 1 ? " Open Tab" : " Open Tabs");

    std::ostringstream payload;
    payload << "{\"id\":" << active->id << ",\"url\":" << json_quote(active->uri) << "}";

    ActionSpec primary;
    primary.kind = "provider";
    primary.action_id = "focus_tab";
    primary.payload_json = payload.str();
    primary.toast = "Switched to " + truncate_utf8(title, 40);

    ActionSpec secondary;
    secondary.kind = "provider";
    secondary.action_id = "new_tab";
    secondary.payload_json = "{}";
    secondary.toast = "Opened new tab in Cirrus";

    os << "{\"kind\":\"status\""
       << ",\"title\":" << json_quote(truncate_utf8(title, 72))
       << ",\"subtitle\":" << json_quote(subtitle)
       << ",\"badge\":" << json_quote(badge)
       << ",\"meta\":\"Switch\""
       << ",\"icon\":{\"kind\":\"desktop\",\"value\":\"com.cirrus.Browser\"}"
       << ",\"accent\":\"#0a84ff\""
       << ",\"action\":";
    write_action_json(os, primary);
    os << ",\"secondary_action\":";
    write_action_json(os, secondary);
    if (!is_internal_url(active->uri)) {
        os << ",\"copy_text\":" << json_quote(active->uri);
    }
    os << "}";
    return os.str();
}

void write_item_json(std::ostringstream& os, const ItemSpec& it) {
    os << "{\"id\":" << json_quote(it.id)
       << ",\"title\":" << json_quote(it.title)
       << ",\"subtitle\":" << json_quote(it.subtitle)
       << ",\"hint\":" << json_quote(it.hint)
       << ",\"category\":" << json_quote(it.category)
       << ",\"score\":" << it.score
       << ",\"icon\":{\"kind\":" << json_quote(it.icon_kind)
       << ",\"value\":" << json_quote(it.icon_value) << "}"
       << ",\"action\":";
    write_action_json(os, it.action);
    if (it.secondary_action) {
        os << ",\"secondary_action\":";
        write_action_json(os, *it.secondary_action);
    }
    os << "}";
}

// ============================================================================
// Request Handlers
// ============================================================================

std::string handle_status(const CirrusDb& db) {
    auto tabs = db.load_open_tabs();
    std::ostringstream os;
    os << "{\"version\":1,\"hero\":" << build_hero_json(tabs)
       << ",\"items\":[],\"toast\":null,\"refresh\":false}";
    return os.str();
}

std::string handle_query(const CirrusDb& db, const JsonValue& req) {
    const std::string raw_q = trim(req.get("query") ? req.get("query")->as_string() : "");
    const bool scoped = req.get("scoped") ? req.get("scoped")->as_bool(false) : false;
    const size_t limit = static_cast<size_t>(std::clamp<int64_t>(
        req.get("limit") ? req.get("limit")->as_int(12) : 12, 1, 40));

    const std::string lower_q = to_lower_ascii(raw_q);
    const auto tokens = split_tokens(lower_q);

    auto tabs = db.load_open_tabs();
    auto bookmarks = db.load_bookmarks();
    auto history = db.load_recent_history(800);

    std::vector<ItemSpec> items;
    std::unordered_set<std::string> emitted_urls;

    const bool empty_query = tokens.empty();

    // 1. Open Tabs (highest score boost)
    size_t empty_tabs_added = 0;
    for (const auto& t : tabs) {
        bool internal = is_internal_url(t.uri);
        std::string title = t.title.empty() ? extract_host(t.uri) : t.title;
        if (title.empty()) title = internal ? "Start Page" : t.uri;
        std::string host = internal ? "" : extract_host(t.uri);

        double score = 0.0;
        if (empty_query) {
            if (!scoped) continue;
            if (internal && tabs.size() > 1) continue;
            if (empty_tabs_added >= std::min<size_t>(limit, 8)) continue;
            score = 920.0 - static_cast<double>(empty_tabs_added) * 6.0;
            if (t.is_active) score += 35.0;
            if (t.is_pinned) score += 15.0;
            ++empty_tabs_added;
        } else {
            if (internal && lower_q.find("start") == std::string::npos &&
                lower_q.find("new") == std::string::npos) {
                continue;
            }
            double m = match_score(tokens, lower_q, to_lower_ascii(title),
                                   to_lower_ascii(t.uri), to_lower_ascii(host));
            if (m < 0.0) continue;
            score = 860.0 + m;
            if (t.is_active) score += 35.0;
            if (t.is_pinned) score += 20.0;
            if (t.is_suspended) score -= 18.0;
        }

        ItemSpec it;
        it.id = "tab:" + std::to_string(t.id);
        it.title = truncate_utf8(title, 84);
        it.subtitle = internal ? "Cirrus Start Page" : pretty_url(t.uri);
        it.hint = t.is_pinned ? "Pinned Tab" : "Open Tab";
        it.category = "Tabs";
        it.score = score;
        it.icon_kind = "glyph";
        it.icon_value = "web";

        std::ostringstream payload;
        payload << "{\"id\":" << t.id << ",\"url\":" << json_quote(t.uri) << "}";
        it.action.kind = "provider";
        it.action.action_id = "focus_tab";
        it.action.payload_json = payload.str();
        it.action.toast = "Switched to " + truncate_utf8(title, 36);

        if (!internal) {
            ActionSpec copy_act;
            copy_act.kind = "copy";
            copy_act.value = t.uri;
            copy_act.toast = "Copied URL";
            it.secondary_action = std::move(copy_act);
            emitted_urls.insert(normalize_url_key(t.uri));
        }

        items.push_back(std::move(it));
    }

    // 2. Bookmarks & Favorites
    size_t empty_bms_added = 0;
    for (const auto& b : bookmarks) {
        std::string url_key = normalize_url_key(b.address);
        if (!url_key.empty() && emitted_urls.count(url_key)) continue;

        std::string title = b.name.empty() ? extract_host(b.address) : b.name;
        std::string host = extract_host(b.address);

        double score = 0.0;
        if (empty_query) {
            if (!scoped) continue;
            if (empty_bms_added >= 4) continue;
            score = 720.0 - static_cast<double>(empty_bms_added) * 5.0;
            if (b.folder_type == 2) score += 25.0;
            ++empty_bms_added;
        } else {
            double m = match_score(tokens, lower_q, to_lower_ascii(title),
                                   to_lower_ascii(b.address), to_lower_ascii(host),
                                   to_lower_ascii(b.keyword));
            if (m < 0.0) continue;
            score = 700.0 + m + (b.folder_type == 2 ? 40.0 : 0.0);
        }

        ItemSpec it;
        it.id = "bookmark:" + std::to_string(b.id);
        it.title = truncate_utf8(title, 84);
        it.subtitle = pretty_url(b.address);
        it.hint = (b.folder_type == 2) ? "Favorite" : "Bookmark";
        it.category = "Bookmarks";
        it.score = score;
        it.icon_kind = "glyph";
        it.icon_value = "web";

        std::ostringstream payload;
        payload << "{\"url\":" << json_quote(b.address) << "}";
        it.action.kind = "provider";
        it.action.action_id = "open_url";
        it.action.payload_json = payload.str();

        ActionSpec copy_act;
        copy_act.kind = "copy";
        copy_act.value = b.address;
        copy_act.toast = "Copied URL";
        it.secondary_action = std::move(copy_act);

        if (!url_key.empty()) emitted_urls.insert(url_key);
        items.push_back(std::move(it));
    }

    // 3. Recent History (deduped against tabs & bookmarks, ranked by recency + match quality)
    const int64_t now_ts = static_cast<int64_t>(std::time(nullptr));
    size_t empty_hist_added = 0;
    for (const auto& h : history) {
        std::string url_key = normalize_url_key(h.address);
        if (url_key.empty() || emitted_urls.count(url_key)) continue;

        std::string title = h.website.empty() ? extract_host(h.address) : h.website;
        if (title.empty()) title = pretty_url(h.address);
        std::string host = extract_host(h.address);

        int64_t age_sec = std::max<int64_t>(0, now_ts - h.visited_at);
        double age_days = static_cast<double>(age_sec) / 86400.0;
        double recency_bonus = 75.0 / (1.0 + age_days * 0.35);

        double score = 0.0;
        if (empty_query) {
            if (!scoped) continue;
            if (empty_hist_added >= 4) continue;
            score = 540.0 + recency_bonus - static_cast<double>(empty_hist_added) * 4.0;
            ++empty_hist_added;
        } else {
            double m = match_score(tokens, lower_q, to_lower_ascii(title),
                                   to_lower_ascii(h.address), to_lower_ascii(host));
            if (m < 0.0) continue;
            score = 520.0 + m + recency_bonus;
        }

        ItemSpec it;
        it.id = "history:" + std::to_string(h.id);
        it.title = truncate_utf8(title, 84);
        it.subtitle = pretty_url(h.address);
        it.hint = "History";
        it.category = "History";
        it.score = score;
        it.icon_kind = "glyph";
        it.icon_value = "web";

        std::ostringstream payload;
        payload << "{\"url\":" << json_quote(h.address) << "}";
        it.action.kind = "provider";
        it.action.action_id = "open_url";
        it.action.payload_json = payload.str();

        ActionSpec copy_act;
        copy_act.kind = "copy";
        copy_act.value = h.address;
        copy_act.toast = "Copied URL";
        it.secondary_action = std::move(copy_act);

        emitted_urls.insert(url_key);
        items.push_back(std::move(it));
    }

    // 4. Scoped URL / Web Search fallbacks
    if (scoped && !empty_query) {
        std::string resolved_url;
        if (looks_like_url(raw_q, resolved_url)) {
            bool explicit_scheme =
                lower_q.rfind("http://", 0) == 0 || lower_q.rfind("https://", 0) == 0;
            ItemSpec url_item;
            url_item.id = "open-url:" + resolved_url;
            url_item.title = "Open " + pretty_url(resolved_url) + " in Cirrus";
            url_item.subtitle = resolved_url;
            url_item.hint = "Open URL";
            url_item.category = "Browser";
            url_item.score = explicit_scheme ? 960.0 : (items.empty() ? 780.0 : 620.0);
            url_item.icon_kind = "glyph";
            url_item.icon_value = "web";

            std::ostringstream payload;
            payload << "{\"url\":" << json_quote(resolved_url) << "}";
            url_item.action.kind = "provider";
            url_item.action.action_id = "open_url";
            url_item.action.payload_json = payload.str();
            items.push_back(std::move(url_item));
        }

        std::string search_url = "https://www.google.com/search?q=" + url_encode(raw_q);
        ItemSpec search_item;
        search_item.id = "search:" + raw_q;
        search_item.title = "Search Google for \"" + truncate_utf8(raw_q, 60) + "\"";
        search_item.subtitle = "Open search results in Cirrus";
        search_item.hint = "Web Search";
        search_item.category = "Search";
        search_item.score = items.empty() ? 700.0 : 420.0;
        search_item.icon_kind = "glyph";
        search_item.icon_value = "web";

        std::ostringstream payload;
        payload << "{\"url\":" << json_quote(search_url) << "}";
        search_item.action.kind = "provider";
        search_item.action.action_id = "open_url";
        search_item.action.payload_json = payload.str();
        items.push_back(std::move(search_item));
    }

    std::stable_sort(items.begin(), items.end(), [](const ItemSpec& a, const ItemSpec& b) {
        return a.score > b.score;
    });
    if (items.size() > limit) items.resize(limit);

    std::ostringstream os;
    os << "{\"version\":1";
    if (scoped && empty_query) {
        os << ",\"hero\":" << build_hero_json(tabs);
    } else {
        os << ",\"hero\":null";
    }
    os << ",\"items\":[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) os << ',';
        write_item_json(os, items[i]);
    }
    os << "],\"toast\":null,\"refresh\":false}";
    return os.str();
}

std::string handle_execute(const JsonValue& req) {
    const std::string action_id = req.get("action_id") ? req.get("action_id")->as_string() : "";
    const JsonValue* payload = req.get("payload");

    std::string toast;
    if (action_id == "focus_tab") {
        int64_t tab_id = (payload && payload->get("id")) ? payload->get("id")->as_int(0) : 0;
        std::string url = (payload && payload->get("url")) ? payload->get("url")->as_string() : "";
        if (tab_id > 0) {
            spawn_cirrus_detached({"--focus-tab", std::to_string(tab_id)});
            toast = "Switched tab in Cirrus";
        } else if (!url.empty()) {
            spawn_cirrus_detached({url});
            toast = "Opened in Cirrus";
        } else {
            spawn_cirrus_detached({});
            toast = "Focused Cirrus";
        }
    } else if (action_id == "open_url") {
        std::string url = (payload && payload->get("url")) ? payload->get("url")->as_string() : "";
        if (!url.empty()) {
            spawn_cirrus_detached({url});
            toast = "Opened in Cirrus";
        } else {
            spawn_cirrus_detached({});
            toast = "Opened Cirrus";
        }
    } else if (action_id == "new_tab") {
        spawn_cirrus_detached({});
        toast = "Opened Cirrus";
    }

    std::ostringstream os;
    os << "{\"version\":1,\"hero\":null,\"items\":[],\"toast\":";
    if (toast.empty()) os << "null";
    else os << json_quote(toast);
    os << ",\"refresh\":false}";
    return os.str();
}

} // namespace

int main() {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::string line;
    if (!std::getline(std::cin, line)) {
        std::cout << "{\"version\":1,\"hero\":null,\"items\":[],\"toast\":null,\"refresh\":false}\n";
        return 0;
    }

    JsonParser parser(line);
    auto req = parser.parse();
    if (!req || req->type != JsonValue::Type::Object) {
        std::cout << "{\"version\":1,\"hero\":null,\"items\":[],\"toast\":null,\"refresh\":false}\n";
        return 0;
    }

    const std::string op = req->get("op") ? req->get("op")->as_string() : "";
    if (op == "execute") {
        std::cout << handle_execute(*req) << '\n';
        return 0;
    }

    CirrusDb db;
    (void)db.open_readonly();

    if (op == "status") {
        std::cout << handle_status(db) << '\n';
    } else if (op == "query") {
        std::cout << handle_query(db, *req) << '\n';
    } else {
        std::cout << "{\"version\":1,\"hero\":null,\"items\":[],\"toast\":null,\"refresh\":false}\n";
    }
    return 0;
}
