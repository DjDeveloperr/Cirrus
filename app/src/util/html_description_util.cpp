#include "html_description_util.h"

#include <common/src/defer.h>
#include <libsoup/soup.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace orion::gtk {

namespace {

constexpr gsize kMaxHtmlBodyBytes = 64 * 1024;
constexpr gsize kReadChunkBytes = 16 * 1024;
constexpr guint kRequestTimeoutSeconds = 8;
constexpr gint64 kRequestBudgetUs = static_cast<gint64>(kRequestTimeoutSeconds) * G_USEC_PER_SEC;
constexpr int kMaxRedirects = 5;
constexpr glong kMaxDescriptionUtf8Chars = 512;

SoupSession*
shared_description_soup_session()
{
    static SoupSession* session = nullptr;
    if (!session) {
        session = soup_session_new();
        soup_session_set_timeout(session, kRequestTimeoutSeconds);
        soup_session_set_user_agent(
            session,
            "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/60.5 Safari/605.1.15");
    }
    return session;
}

bool
ascii_iequals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool
is_ascii_space(char ch) noexcept
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

bool
is_allowed_http_uri(const char* uri)
{
    if (!uri || uri[0] == '\0') {
        return false;
    }
    GUri* parsed = g_uri_parse(uri, G_URI_FLAGS_NONE, nullptr);
    if (!parsed) {
        return false;
    }
    defer([parsed] { g_uri_unref(parsed); });

    const char* scheme = g_uri_get_scheme(parsed);
    const char* host = g_uri_get_host(parsed);
    if (!scheme || !host || host[0] == '\0') {
        return false;
    }
    return ascii_iequals(scheme, "http") || ascii_iequals(scheme, "https");
}

bool
is_html_like_content_type(const char* content_type) noexcept
{
    if (!content_type || content_type[0] == '\0') {
        return true;
    }
    const std::string_view ct(content_type);
    return ascii_iequals(ct, "text/html") ||
           ascii_iequals(ct, "application/xhtml+xml") ||
           ascii_iequals(ct, "text/plain");
}

void
append_unichar_utf8(std::string& out, gunichar cp)
{
    if (cp == 0 || !g_unichar_validate(cp)) {
        return;
    }
    char buf[8];
    const gint len = g_unichar_to_utf8(cp, buf);
    if (len > 0) {
        out.append(buf, static_cast<size_t>(len));
    }
}

std::string
decode_html_entities(std::string_view input)
{
    std::string out;
    out.reserve(input.size());

    size_t i = 0;
    while (i < input.size()) {
        if (input[i] != '&') {
            out.push_back(input[i++]);
            continue;
        }
        const size_t semi = input.find(';', i + 1);
        if (semi == std::string_view::npos || semi - i > 12) {
            out.push_back(input[i++]);
            continue;
        }
        const std::string_view entity = input.substr(i + 1, semi - i - 1);
        bool decoded = true;
        if (entity == "amp") {
            out.push_back('&');
        } else if (entity == "lt") {
            out.push_back('<');
        } else if (entity == "gt") {
            out.push_back('>');
        } else if (entity == "quot") {
            out.push_back('"');
        } else if (entity == "apos" || entity == "#39") {
            out.push_back('\'');
        } else if (entity == "nbsp") {
            out.push_back(' ');
        } else if (entity == "ndash") {
            append_unichar_utf8(out, 0x2013);
        } else if (entity == "mdash") {
            append_unichar_utf8(out, 0x2014);
        } else if (entity == "hellip") {
            append_unichar_utf8(out, 0x2026);
        } else if (entity.size() >= 2 && entity[0] == '#') {
            uint32_t codepoint = 0;
            bool valid_num = false;
            if (entity.size() >= 3 && (entity[1] == 'x' || entity[1] == 'X')) {
                valid_num = true;
                for (size_t k = 2; k < entity.size(); ++k) {
                    const char c = entity[k];
                    uint32_t digit = 0;
                    if (c >= '0' && c <= '9') {
                        digit = static_cast<uint32_t>(c - '0');
                    } else if (c >= 'a' && c <= 'f') {
                        digit = static_cast<uint32_t>(10 + (c - 'a'));
                    } else if (c >= 'A' && c <= 'F') {
                        digit = static_cast<uint32_t>(10 + (c - 'A'));
                    } else {
                        valid_num = false;
                        break;
                    }
                    codepoint = (codepoint << 4) | digit;
                    if (codepoint > 0x10FFFFu) {
                        valid_num = false;
                        break;
                    }
                }
            } else {
                valid_num = true;
                for (size_t k = 1; k < entity.size(); ++k) {
                    const char c = entity[k];
                    if (c < '0' || c > '9') {
                        valid_num = false;
                        break;
                    }
                    codepoint = codepoint * 10u + static_cast<uint32_t>(c - '0');
                    if (codepoint > 0x10FFFFu) {
                        valid_num = false;
                        break;
                    }
                }
            }
            if (valid_num && codepoint > 0 && g_unichar_validate(static_cast<gunichar>(codepoint))) {
                append_unichar_utf8(out, static_cast<gunichar>(codepoint));
            } else {
                decoded = false;
            }
        } else {
            decoded = false;
        }

        if (decoded) {
            i = semi + 1;
        } else {
            out.push_back(input[i++]);
        }
    }
    return out;
}

std::string
normalize_description(std::string_view raw)
{
    if (raw.empty()) {
        return {};
    }
    const std::string decoded = decode_html_entities(raw);
    std::string collapsed;
    collapsed.reserve(decoded.size());

    bool in_space = true;
    for (char ch : decoded) {
        if (is_ascii_space(ch)) {
            if (!in_space) {
                collapsed.push_back(' ');
                in_space = true;
            }
        } else {
            collapsed.push_back(ch);
            in_space = false;
        }
    }
    while (!collapsed.empty() && collapsed.back() == ' ') {
        collapsed.pop_back();
    }
    if (collapsed.empty()) {
        return {};
    }

    gchar* valid_utf8 = g_utf8_make_valid(collapsed.data(), static_cast<gssize>(collapsed.size()));
    if (!valid_utf8) {
        return {};
    }
    defer([valid_utf8] { g_free(valid_utf8); });

    const glong char_len = g_utf8_strlen(valid_utf8, -1);
    if (char_len <= kMaxDescriptionUtf8Chars) {
        return std::string(valid_utf8);
    }

    const gchar* cutoff = g_utf8_offset_to_pointer(valid_utf8, kMaxDescriptionUtf8Chars);
    return std::string(valid_utf8, static_cast<size_t>(cutoff - valid_utf8));
}

// Find the closing '>' of an HTML tag starting at index `open_pos`, respecting quotes.
size_t
find_tag_end(std::string_view html, size_t open_pos) noexcept
{
    char quote = '\0';
    for (size_t i = open_pos + 1; i < html.size(); ++i) {
        const char ch = html[i];
        if (quote != '\0') {
            if (ch == quote) {
                quote = '\0';
            }
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        } else if (ch == '>') {
            return i;
        }
    }
    return std::string_view::npos;
}

// Find matching closing tag `</tag_name` case-insensitively starting from `pos`.
size_t
find_closing_tag(std::string_view html, size_t pos, std::string_view tag_name) noexcept
{
    size_t i = pos;
    while (i < html.size()) {
        const size_t lt = html.find('<', i);
        if (lt == std::string_view::npos) {
            return std::string_view::npos;
        }
        if (lt + 2 + tag_name.size() <= html.size() && html[lt + 1] == '/') {
            const std::string_view candidate = html.substr(lt + 2, tag_name.size());
            if (ascii_iequals(candidate, tag_name)) {
                const size_t after = lt + 2 + tag_name.size();
                if (after == html.size() || is_ascii_space(html[after]) || html[after] == '>') {
                    const size_t close_gt = html.find('>', after);
                    return close_gt == std::string_view::npos ? html.size() : close_gt + 1;
                }
            }
        }
        i = lt + 1;
    }
    return html.size();
}

void
parse_meta_tag_attributes(
    std::string_view tag_body,
    std::string_view& out_name,
    std::string_view& out_property,
    std::string_view& out_content) noexcept
{
    out_name = {};
    out_property = {};
    out_content = {};

    size_t i = 0;
    while (i < tag_body.size()) {
        while (i < tag_body.size() && (is_ascii_space(tag_body[i]) || tag_body[i] == '/')) {
            ++i;
        }
        if (i >= tag_body.size()) {
            break;
        }

        const size_t key_start = i;
        while (i < tag_body.size() && !is_ascii_space(tag_body[i]) && tag_body[i] != '=' && tag_body[i] != '/') {
            ++i;
        }
        const std::string_view key = tag_body.substr(key_start, i - key_start);

        while (i < tag_body.size() && is_ascii_space(tag_body[i])) {
            ++i;
        }
        std::string_view val;
        if (i < tag_body.size() && tag_body[i] == '=') {
            ++i;
            while (i < tag_body.size() && is_ascii_space(tag_body[i])) {
                ++i;
            }
            if (i < tag_body.size() && (tag_body[i] == '"' || tag_body[i] == '\'')) {
                const char quote = tag_body[i++];
                const size_t val_start = i;
                while (i < tag_body.size() && tag_body[i] != quote) {
                    ++i;
                }
                val = tag_body.substr(val_start, i - val_start);
                if (i < tag_body.size()) {
                    ++i;
                }
            } else {
                const size_t val_start = i;
                while (i < tag_body.size() && !is_ascii_space(tag_body[i])) {
                    ++i;
                }
                val = tag_body.substr(val_start, i - val_start);
            }
        }

        if (ascii_iequals(key, "name")) {
            out_name = val;
        } else if (ascii_iequals(key, "property")) {
            out_property = val;
        } else if (ascii_iequals(key, "content")) {
            out_content = val;
        }
    }
}

std::string
extract_html_description(std::string_view html)
{
    std::string meta_desc;
    std::string og_desc;
    std::string first_p;

    size_t i = 0;
    while (i < html.size()) {
        const size_t lt = html.find('<', i);
        if (lt == std::string_view::npos) {
            break;
        }
        if (lt + 3 < html.size() && html.substr(lt, 4) == "<!--") {
            const size_t end_comment = html.find("-->", lt + 4);
            i = (end_comment == std::string_view::npos) ? html.size() : (end_comment + 3);
            continue;
        }

        const size_t gt = find_tag_end(html, lt);
        if (gt == std::string_view::npos) {
            break;
        }

        size_t name_start = lt + 1;
        while (name_start < gt && is_ascii_space(html[name_start])) {
            ++name_start;
        }
        if (name_start >= gt || html[name_start] == '/' || html[name_start] == '!' || html[name_start] == '?') {
            i = gt + 1;
            continue;
        }

        size_t name_end = name_start;
        while (name_end < gt && !is_ascii_space(html[name_end]) && html[name_end] != '/') {
            ++name_end;
        }
        const std::string_view tag_name = html.substr(name_start, name_end - name_start);

        if (ascii_iequals(tag_name, "script") ||
            ascii_iequals(tag_name, "style") ||
            ascii_iequals(tag_name, "noscript") ||
            ascii_iequals(tag_name, "svg")) {
            i = find_closing_tag(html, gt + 1, tag_name);
            continue;
        }

        if (ascii_iequals(tag_name, "meta")) {
            std::string_view attr_name;
            std::string_view attr_property;
            std::string_view attr_content;
            parse_meta_tag_attributes(
                html.substr(name_end, gt - name_end),
                attr_name,
                attr_property,
                attr_content);

            if (!attr_content.empty()) {
                if (meta_desc.empty() && ascii_iequals(attr_name, "description")) {
                    meta_desc = normalize_description(attr_content);
                    if (!meta_desc.empty()) {
                        return meta_desc;
                    }
                } else if (og_desc.empty() &&
                           (ascii_iequals(attr_property, "og:description") ||
                            ascii_iequals(attr_name, "og:description"))) {
                    og_desc = normalize_description(attr_content);
                }
            }
            i = gt + 1;
            continue;
        }

        if (first_p.empty() && ascii_iequals(tag_name, "p")) {
            // Check for self-closing <p/>
            const bool self_closing = (gt > name_end && html[gt - 1] == '/');
            if (!self_closing) {
                std::string p_text;
                size_t p_pos = gt + 1;
                while (p_pos < html.size()) {
                    const size_t next_lt = html.find('<', p_pos);
                    if (next_lt == std::string_view::npos) {
                        p_text.append(html.substr(p_pos));
                        p_pos = html.size();
                        break;
                    }
                    p_text.append(html.substr(p_pos, next_lt - p_pos));

                    if (next_lt + 3 < html.size() && html.substr(next_lt, 4) == "<!--") {
                        const size_t end_c = html.find("-->", next_lt + 4);
                        p_pos = (end_c == std::string_view::npos) ? html.size() : (end_c + 3);
                        continue;
                    }
                    const size_t next_gt = find_tag_end(html, next_lt);
                    if (next_gt == std::string_view::npos) {
                        p_pos = html.size();
                        break;
                    }

                    size_t inner_start = next_lt + 1;
                    const bool closing = (inner_start < next_gt && html[inner_start] == '/');
                    if (closing) {
                        ++inner_start;
                    }
                    while (inner_start < next_gt && is_ascii_space(html[inner_start])) {
                        ++inner_start;
                    }
                    size_t inner_end = inner_start;
                    while (inner_end < next_gt && !is_ascii_space(html[inner_end]) && html[inner_end] != '/') {
                        ++inner_end;
                    }
                    const std::string_view inner_tag = html.substr(inner_start, inner_end - inner_start);

                    if (closing && ascii_iequals(inner_tag, "p")) {
                        p_pos = next_gt + 1;
                        break;
                    }
                    if (!closing &&
                        (ascii_iequals(inner_tag, "script") || ascii_iequals(inner_tag, "style"))) {
                        p_pos = find_closing_tag(html, next_gt + 1, inner_tag);
                        continue;
                    }
                    if (ascii_iequals(inner_tag, "br")) {
                        p_text.push_back(' ');
                    }
                    p_pos = next_gt + 1;
                }

                first_p = normalize_description(p_text);
                i = p_pos;
                continue;
            }
        }

        i = gt + 1;
    }

    if (!meta_desc.empty()) {
        return meta_desc;
    }
    if (!og_desc.empty()) {
        return og_desc;
    }
    return first_p;
}

struct DescriptionFetchState {
    std::function<void(const char*)> callback;
    SoupMessage* msg = nullptr;
    GInputStream* stream = nullptr;
    GByteArray* body = nullptr;
    gint64 deadline_us = 0;
    int redirects_followed = 0;

    ~DescriptionFetchState()
    {
        if (stream) {
            g_input_stream_close_async(stream, G_PRIORITY_DEFAULT_IDLE, nullptr, nullptr, nullptr);
            g_object_unref(stream);
        }
        if (msg) {
            g_object_unref(msg);
        }
        if (body) {
            g_byte_array_unref(body);
        }
    }
};

void start_http_fetch(std::unique_ptr<DescriptionFetchState> state, const std::string& url);

void
finish_fetch_with_result(std::unique_ptr<DescriptionFetchState> state, const char* description)
{
    if (state && state->callback) {
        state->callback(description);
    }
}

void
finish_fetch_from_body(std::unique_ptr<DescriptionFetchState> state)
{
    if (!state->body || state->body->len == 0) {
        finish_fetch_with_result(std::move(state), nullptr);
        return;
    }

    const std::string_view html(
        reinterpret_cast<const char*>(state->body->data),
        static_cast<size_t>(state->body->len));
    const std::string description = extract_html_description(html);
    finish_fetch_with_result(
        std::move(state),
        description.empty() ? nullptr : description.c_str());
}

void
read_next_body_chunk(std::unique_ptr<DescriptionFetchState> state)
{
    if (!state->stream || state->body->len >= kMaxHtmlBodyBytes ||
        g_get_monotonic_time() > state->deadline_us) {
        finish_fetch_from_body(std::move(state));
        return;
    }

    const gsize remaining = kMaxHtmlBodyBytes - state->body->len;
    const gsize chunk_size = std::min<gsize>(remaining, kReadChunkBytes);
    DescriptionFetchState* raw = state.release();
    g_input_stream_read_bytes_async(
        raw->stream,
        chunk_size,
        G_PRIORITY_DEFAULT_IDLE,
        nullptr,
        [](GObject* source, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<DescriptionFetchState> st(static_cast<DescriptionFetchState*>(user_data));
            GBytes* chunk = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), res, nullptr);
            gsize n = 0;
            if (chunk) {
                const auto* ptr = static_cast<const guint8*>(g_bytes_get_data(chunk, &n));
                if (n > 0) {
                    const gsize allowed = std::min<gsize>(n, kMaxHtmlBodyBytes - st->body->len);
                    if (allowed > 0) {
                        g_byte_array_append(st->body, ptr, static_cast<guint>(allowed));
                    }
                }
                g_bytes_unref(chunk);
            }

            if (n == 0 || st->body->len >= kMaxHtmlBodyBytes ||
                g_get_monotonic_time() > st->deadline_us) {
                finish_fetch_from_body(std::move(st));
            } else {
                read_next_body_chunk(std::move(st));
            }
        },
        raw);
}

void
start_http_fetch(std::unique_ptr<DescriptionFetchState> state, const std::string& url)
{
    if (!is_allowed_http_uri(url.c_str()) || g_get_monotonic_time() > state->deadline_us) {
        finish_fetch_with_result(std::move(state), nullptr);
        return;
    }

    if (state->stream) {
        g_input_stream_close_async(state->stream, G_PRIORITY_DEFAULT_IDLE, nullptr, nullptr, nullptr);
        g_clear_object(&state->stream);
    }
    g_clear_object(&state->msg);

    SoupMessage* msg = soup_message_new("GET", url.c_str());
    if (!msg) {
        finish_fetch_with_result(std::move(state), nullptr);
        return;
    }
    soup_message_add_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
    soup_message_headers_replace(
        soup_message_get_request_headers(msg),
        "Accept",
        "text/html,application/xhtml+xml;q=0.9,*/*;q=0.1");

    state->msg = msg;
    DescriptionFetchState* raw = state.release();
    soup_session_send_async(
        shared_description_soup_session(),
        msg,
        G_PRIORITY_DEFAULT_IDLE,
        nullptr,
        [](GObject* source, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<DescriptionFetchState> st(static_cast<DescriptionFetchState*>(user_data));
            st->stream = soup_session_send_finish(SOUP_SESSION(source), res, nullptr);
            if (!st->stream || !st->msg) {
                finish_fetch_with_result(std::move(st), nullptr);
                return;
            }

            const guint status = soup_message_get_status(st->msg);
            if (status == SOUP_STATUS_MOVED_PERMANENTLY ||
                status == SOUP_STATUS_FOUND ||
                status == SOUP_STATUS_SEE_OTHER ||
                status == SOUP_STATUS_TEMPORARY_REDIRECT ||
                status == SOUP_STATUS_PERMANENT_REDIRECT) {
                if (st->redirects_followed >= kMaxRedirects) {
                    finish_fetch_with_result(std::move(st), nullptr);
                    return;
                }
                const char* location = soup_message_headers_get_one(
                    soup_message_get_response_headers(st->msg), "Location");
                GUri* base_uri = soup_message_get_uri(st->msg);
                if (!location || location[0] == '\0' || !base_uri) {
                    finish_fetch_with_result(std::move(st), nullptr);
                    return;
                }
                GUri* next_uri = g_uri_parse_relative(base_uri, location, G_URI_FLAGS_NONE, nullptr);
                if (!next_uri) {
                    finish_fetch_with_result(std::move(st), nullptr);
                    return;
                }
                gchar* resolved = g_uri_to_string(next_uri);
                g_uri_unref(next_uri);
                if (!resolved) {
                    finish_fetch_with_result(std::move(st), nullptr);
                    return;
                }
                std::string next_url(resolved);
                g_free(resolved);

                st->redirects_followed++;
                start_http_fetch(std::move(st), next_url);
                return;
            }

            if (status < 200 || status >= 300) {
                finish_fetch_with_result(std::move(st), nullptr);
                return;
            }

            const char* content_type = soup_message_headers_get_content_type(
                soup_message_get_response_headers(st->msg), nullptr);
            if (!is_html_like_content_type(content_type)) {
                finish_fetch_with_result(std::move(st), nullptr);
                return;
            }

            read_next_body_chunk(std::move(st));
        },
        raw);
}

} // namespace

template<typename T> void
execute_with_uri_description(void(*cb)(const char*, T*), const gchar* uri, T* data)
{
    if (!cb) {
        return;
    }
    if (!uri || !is_allowed_http_uri(uri)) {
        cb(nullptr, data);
        return;
    }

    auto state = std::make_unique<DescriptionFetchState>();
    state->callback = [cb, data](const char* desc) {
        cb(desc, data);
    };
    state->body = g_byte_array_sized_new(static_cast<guint>(kReadChunkBytes));
    state->deadline_us = g_get_monotonic_time() + kRequestBudgetUs;
    start_http_fetch(std::move(state), std::string(uri));
}

template void execute_with_uri_description<orion::ReadingListEntryId>(
    void(*cb)(const char*, orion::ReadingListEntryId*), const gchar* uri, orion::ReadingListEntryId* data
);

void
load_gtk_label_from_uri_description(GtkLabel* label, const gchar* uri)
{
    g_object_ref(label);
    execute_with_uri_description<GtkLabel>([](const char* desc, GtkLabel* data){
        if(desc) gtk_label_set_label(data, desc);
        g_object_unref(data);
    }, uri, label);
}

} // namespace orion::gtk
