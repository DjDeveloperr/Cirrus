#include "platform/icp/icp_client.h"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace orion::icp {

namespace {

constexpr int kFastConnectTimeoutMs = 250;
constexpr int kFastIoTimeoutMs = 2000;
constexpr int kAuthIoTimeoutMs = 65000;
constexpr int kNetworkIoTimeoutMs = 45000;
constexpr size_t kMaxResponseBytes = 16 * 1024 * 1024;

// ---------------------------------------------------------------------------
// Minimal zero-exception JSON writer & parser
// ---------------------------------------------------------------------------

void
append_json_string(std::string& out, const std::string& s)
{
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
        case '"':
            out.append("\\\"");
            break;
        case '\\':
            out.append("\\\\");
            break;
        case '\b':
            out.append("\\b");
            break;
        case '\f':
            out.append("\\f");
            break;
        case '\n':
            out.append("\\n");
            break;
        case '\r':
            out.append("\\r");
            break;
        case '\t':
            out.append("\\t");
            break;
        default:
            if (ch < 0x20) {
                static constexpr char kHex[] = "0123456789abcdef";
                out.append("\\u00");
                out.push_back(kHex[(ch >> 4) & 0x0F]);
                out.push_back(kHex[ch & 0x0F]);
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

struct JsonValue {
    enum class Type { Null, Bool, Int, Double, String, Array, Object };
    Type type = Type::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    double double_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> array_val;
    std::map<std::string, JsonValue> object_val;

    const JsonValue* get(const std::string& key) const
    {
        if (type != Type::Object) {
            return nullptr;
        }
        auto it = object_val.find(key);
        return it == object_val.end() ? nullptr : &it->second;
    }

    bool as_bool(bool fallback = false) const
    {
        return type == Type::Bool ? bool_val : fallback;
    }

    int64_t as_int64(int64_t fallback = 0) const
    {
        if (type == Type::Int) {
            return int_val;
        }
        if (type == Type::Double) {
            return static_cast<int64_t>(double_val);
        }
        return fallback;
    }

    int32_t as_int32(int32_t fallback = 0) const
    {
        return static_cast<int32_t>(as_int64(fallback));
    }

    std::string as_string(const std::string& fallback = {}) const
    {
        return type == Type::String ? str_val : fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input)
        : m_input(input)
    {
    }

    bool parse(JsonValue* out)
    {
        skip_ws();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_ws();
        return m_pos == m_input.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws()
    {
        while (m_pos < m_input.size()) {
            const char c = m_input[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue* out, int depth)
    {
        if (depth > kMaxDepth || m_pos >= m_input.size()) {
            return false;
        }
        skip_ws();
        if (m_pos >= m_input.size()) {
            return false;
        }
        const char c = m_input[m_pos];
        if (c == '{') {
            return parse_object(out, depth + 1);
        }
        if (c == '[') {
            return parse_array(out, depth + 1);
        }
        if (c == '"') {
            out->type = JsonValue::Type::String;
            return parse_string(&out->str_val);
        }
        if (c == 't' && m_input.compare(m_pos, 4, "true") == 0) {
            m_pos += 4;
            out->type = JsonValue::Type::Bool;
            out->bool_val = true;
            return true;
        }
        if (c == 'f' && m_input.compare(m_pos, 5, "false") == 0) {
            m_pos += 5;
            out->type = JsonValue::Type::Bool;
            out->bool_val = false;
            return true;
        }
        if (c == 'n' && m_input.compare(m_pos, 4, "null") == 0) {
            m_pos += 4;
            out->type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return false;
    }

    bool parse_object(JsonValue* out, int depth)
    {
        out->type = JsonValue::Type::Object;
        out->object_val.clear();
        ++m_pos; // '{'
        skip_ws();
        if (m_pos < m_input.size() && m_input[m_pos] == '}') {
            ++m_pos;
            return true;
        }
        while (m_pos < m_input.size()) {
            skip_ws();
            if (m_pos >= m_input.size() || m_input[m_pos] != '"') {
                return false;
            }
            std::string key;
            if (!parse_string(&key)) {
                return false;
            }
            skip_ws();
            if (m_pos >= m_input.size() || m_input[m_pos] != ':') {
                return false;
            }
            ++m_pos;
            JsonValue val;
            if (!parse_value(&val, depth)) {
                return false;
            }
            out->object_val[std::move(key)] = std::move(val);
            skip_ws();
            if (m_pos < m_input.size() && m_input[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_input.size() && m_input[m_pos] == '}') {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_array(JsonValue* out, int depth)
    {
        out->type = JsonValue::Type::Array;
        out->array_val.clear();
        ++m_pos; // '['
        skip_ws();
        if (m_pos < m_input.size() && m_input[m_pos] == ']') {
            ++m_pos;
            return true;
        }
        while (m_pos < m_input.size()) {
            JsonValue elem;
            if (!parse_value(&elem, depth)) {
                return false;
            }
            out->array_val.push_back(std::move(elem));
            skip_ws();
            if (m_pos < m_input.size() && m_input[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_input.size() && m_input[m_pos] == ']') {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }

    static bool parse_hex4(const std::string& s, size_t pos, uint32_t* out)
    {
        if (pos + 4 > s.size()) {
            return false;
        }
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i) {
            const char c = s[pos + i];
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        *out = v;
        return true;
    }

    static void append_utf8(std::string* out, uint32_t cp)
    {
        if (cp <= 0x7F) {
            out->push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out->push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out->push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out->push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parse_string(std::string* out)
    {
        if (m_pos >= m_input.size() || m_input[m_pos] != '"') {
            return false;
        }
        ++m_pos;
        out->clear();
        while (m_pos < m_input.size()) {
            const char c = m_input[m_pos++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return false;
            }
            if (c != '\\') {
                out->push_back(c);
                continue;
            }
            if (m_pos >= m_input.size()) {
                return false;
            }
            const char esc = m_input[m_pos++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
                out->push_back(esc);
                break;
            case 'b':
                out->push_back('\b');
                break;
            case 'f':
                out->push_back('\f');
                break;
            case 'n':
                out->push_back('\n');
                break;
            case 'r':
                out->push_back('\r');
                break;
            case 't':
                out->push_back('\t');
                break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(m_input, m_pos, &cp)) {
                    return false;
                }
                m_pos += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    // High surrogate: consume paired low surrogate if present.
                    if (m_pos + 6 <= m_input.size() &&
                        m_input[m_pos] == '\\' && m_input[m_pos + 1] == 'u') {
                        uint32_t low = 0;
                        if (parse_hex4(m_input, m_pos + 2, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                            m_pos += 6;
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                }
                append_utf8(out, cp);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool parse_number(JsonValue* out)
    {
        const size_t start = m_pos;
        bool is_float = false;
        if (m_pos < m_input.size() && m_input[m_pos] == '-') {
            ++m_pos;
        }
        if (m_pos >= m_input.size() || !std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
            return false;
        }
        while (m_pos < m_input.size() && std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
            ++m_pos;
        }
        if (m_pos < m_input.size() && m_input[m_pos] == '.') {
            is_float = true;
            ++m_pos;
            if (m_pos >= m_input.size() || !std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                return false;
            }
            while (m_pos < m_input.size() && std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                ++m_pos;
            }
        }
        if (m_pos < m_input.size() && (m_input[m_pos] == 'e' || m_input[m_pos] == 'E')) {
            is_float = true;
            ++m_pos;
            if (m_pos < m_input.size() && (m_input[m_pos] == '+' || m_input[m_pos] == '-')) {
                ++m_pos;
            }
            if (m_pos >= m_input.size() || !std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                return false;
            }
            while (m_pos < m_input.size() && std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                ++m_pos;
            }
        }

        const std::string slice = m_input.substr(start, m_pos - start);
        char* endptr = nullptr;
        errno = 0;
        if (is_float) {
            const double v = std::strtod(slice.c_str(), &endptr);
            if (errno != 0 || endptr != slice.c_str() + slice.size()) {
                return false;
            }
            out->type = JsonValue::Type::Double;
            out->double_val = v;
        } else {
            const long long v = std::strtoll(slice.c_str(), &endptr, 10);
            if (errno != 0 || endptr != slice.c_str() + slice.size()) {
                return false;
            }
            out->type = JsonValue::Type::Int;
            out->int_val = static_cast<int64_t>(v);
        }
        return true;
    }

    const std::string& m_input;
    size_t m_pos = 0;
};

// ---------------------------------------------------------------------------
// Non-blocking POSIX AF_UNIX socket transport
// ---------------------------------------------------------------------------

struct ScopedFd {
    int fd = -1;
    explicit ScopedFd(int f = -1) : fd(f) {}
    ~ScopedFd()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
};

int
remaining_ms(std::chrono::steady_clock::time_point deadline)
{
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    return ms > 0 ? static_cast<int>(ms) : 1;
}

int
connect_unix_socket(const std::string& path, int timeout_ms)
{
    if (path.empty()) {
        return -1;
    }

    struct sockaddr_un addr{};
    if (path.size() >= sizeof(addr.sun_path)) {
        return -1;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
        return fd;
    }

    if (errno != EINPROGRESS && errno != EAGAIN) {
        ::close(fd);
        return -1;
    }

    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    int rc = 0;
    do {
        rc = ::poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);

    if (rc <= 0) {
        ::close(fd);
        return -1;
    }

    int so_error = 0;
    socklen_t len = sizeof(so_error);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len) != 0 || so_error != 0) {
        ::close(fd);
        return -1;
    }

#ifdef SO_PEERCRED
    struct ucred cred{};
    socklen_t cred_len = sizeof(cred);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0) {
        if (cred.uid != ::geteuid()) {
            ::close(fd);
            return -1;
        }
    }
#endif
    return fd;
}

bool
send_all(int fd, const std::string& data, std::chrono::steady_clock::time_point deadline)
{
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(
            fd,
            data.data() + sent,
            data.size() - sent,
            MSG_NOSIGNAL
        );
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const int wait_ms = remaining_ms(deadline);
            if (wait_ms <= 0) {
                return false;
            }
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            int rc = 0;
            do {
                rc = ::poll(&pfd, 1, wait_ms);
            } while (rc < 0 && errno == EINTR);
            if (rc <= 0) {
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

bool
recv_line(int fd, std::string* out_line, std::chrono::steady_clock::time_point deadline)
{
    out_line->clear();
    char buf[4096];
    while (out_line->size() < kMaxResponseBytes) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            const size_t prev_size = out_line->size();
            out_line->append(buf, static_cast<size_t>(n));
            const size_t nl = out_line->find('\n', prev_size);
            if (nl != std::string::npos) {
                out_line->resize(nl);
                return true;
            }
            continue;
        }
        if (n == 0) {
            return !out_line->empty();
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            const int wait_ms = remaining_ms(deadline);
            if (wait_ms <= 0) {
                return false;
            }
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            int rc = 0;
            do {
                rc = ::poll(&pfd, 1, wait_ms);
            } while (rc < 0 && errno == EINTR);
            if (rc <= 0) {
                return false;
            }
            continue;
        }
        return false;
    }
    return false;
}

struct RpcResult {
    bool connected = false;
    bool parsed = false;
    JsonValue root;
};

RpcResult
rpc_call(const std::string& request_json, const std::string& socket_path, int io_timeout_ms)
{
    RpcResult result;
    const std::string path = socket_path.empty() ? default_socket_path() : socket_path;
    ScopedFd sock(connect_unix_socket(path, kFastConnectTimeoutMs));
    if (sock.fd < 0) {
        return result;
    }
    result.connected = true;

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(io_timeout_ms);

    std::string payload = request_json;
    payload.push_back('\n');
    if (!send_all(sock.fd, payload, deadline)) {
        return result;
    }

    std::string response_line;
    if (!recv_line(sock.fd, &response_line, deadline)) {
        return result;
    }

    JsonParser parser(response_line);
    if (!parser.parse(&result.root) || result.root.type != JsonValue::Type::Object) {
        return result;
    }
    result.parsed = true;
    return result;
}

Status
parse_status_reply(const RpcResult& rpc)
{
    Status st;
    st.connected = rpc.connected;
    if (!rpc.parsed) {
        return st;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) st.ok = v->as_bool();
    if (const auto* v = r.get("logged_in")) st.logged_in = v->as_bool();
    if (const auto* v = r.get("joined")) st.joined = v->as_bool();
    if (const auto* v = r.get("syncing")) st.syncing = v->as_bool();
    if (const auto* v = r.get("last_sync_ts")) st.last_sync_ts = v->as_int64();
    if (const auto* v = r.get("last_error")) st.last_error = v->as_string();
    if (st.last_error.empty()) {
        if (const auto* v = r.get("error")) st.last_error = v->as_string();
    }
    if (const auto* v = r.get("account")) st.account = v->as_string();
    if (const auto* v = r.get("password_count")) st.password_count = v->as_int32();
    if (const auto* v = r.get("totp_count")) st.totp_count = v->as_int32();
    if (const auto* v = r.get("passkey_count")) st.passkey_count = v->as_int32();
    if (const auto* v = r.get("require_auth")) st.require_auth = v->as_bool();
    if (const auto* v = r.get("auto_sync_minutes")) st.auto_sync_minutes = v->as_int32(15);
    if (const auto* v = r.get("idle_lock_minutes")) st.idle_lock_minutes = v->as_int32(30);
    if (const auto* v = r.get("login_state")) st.login_state = v->as_string();
    if (const auto* v = r.get("security_backend")) st.security_backend = v->as_string();
    if (const auto* v = r.get("security_detail")) st.security_detail = v->as_string();
    if (const auto* v = r.get("hardware_backed")) st.hardware_backed = v->as_bool();
    if (const auto* v = r.get("tpm_available")) st.tpm_available = v->as_bool();
    if (const auto* v = r.get("sep_available")) st.sep_available = v->as_bool();
    return st;
}

QueryReply
parse_query_reply(const RpcResult& rpc)
{
    QueryReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("auth_required")) out.auth_required = v->as_bool();
    if (const auto* v = r.get("error")) out.error = v->as_string();

    if (const auto* arr = r.get("credentials"); arr && arr->type == JsonValue::Type::Array) {
        out.credentials.reserve(arr->array_val.size());
        for (const auto& item : arr->array_val) {
            if (item.type != JsonValue::Type::Object) {
                continue;
            }
            Credential cred;
            if (const auto* v = item.get("url")) cred.url = v->as_string();
            if (const auto* v = item.get("domain")) cred.domain = v->as_string();
            if (const auto* v = item.get("username")) cred.username = v->as_string();
            if (const auto* v = item.get("password")) cred.password = v->as_string();
            if (const auto* v = item.get("title")) cred.title = v->as_string();
            if (const auto* v = item.get("group")) cred.group = v->as_string();
            if (const auto* v = item.get("record_uuid")) cred.record_uuid = v->as_string();
            if (const auto* v = item.get("etag")) cred.etag = v->as_string();
            if (const auto* v = item.get("verification_code")) cred.verification_code = v->as_string();
            if (const auto* v = item.get("totp_expires")) cred.totp_expires = v->as_int64();
            if (const auto* v = item.get("totp_period")) cred.totp_period = v->as_int32();
            if (const auto* v = item.get("has_totp")) cred.has_totp = v->as_bool();
            if (cred.url.empty() && !cred.domain.empty()) {
                cred.url = "https://" + cred.domain;
            } else if (!cred.url.empty() && cred.url.find("://") == std::string::npos) {
                cred.url = "https://" + cred.url;
            }
            if (!cred.url.empty()) {
                out.credentials.push_back(std::move(cred));
            }
        }
    }
    return out;
}

LoginReply
parse_login_reply(const RpcResult& rpc)
{
    LoginReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        if (!rpc.connected) {
            out.state = "error";
            out.error = "Could not connect to iCloud Keychain daemon";
        } else {
            out.state = "error";
            out.error = "Invalid response from iCloud Keychain daemon";
        }
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("state")) out.state = v->as_string();
    if (const auto* v = r.get("factor")) out.factor = v->as_string();
    if (const auto* v = r.get("message")) out.message = v->as_string();
    if (const auto* v = r.get("error")) out.error = v->as_string();
    if (const auto* v = r.get("password_count")) out.password_count = v->as_int32();
    if (const auto* arr = r.get("bottles"); arr && arr->type == JsonValue::Type::Array) {
        for (const auto& item : arr->array_val) {
            if (item.type != JsonValue::Type::Object) {
                continue;
            }
            EscrowBottle b;
            if (const auto* v = item.get("index")) b.index = v->as_int32();
            if (const auto* v = item.get("label")) b.label = v->as_string();
            out.bottles.push_back(std::move(b));
        }
    }
    return out;
}

std::mutex g_managed_daemon_mutex;
pid_t g_managed_daemon_pid = -1;
std::chrono::steady_clock::time_point g_last_failed_launch{};
bool g_has_failed_launch = false;

struct DaemonCommand {
    std::string exec_path;
    std::vector<std::string> args;
};

bool
is_trusted_executable_file(const std::filesystem::path& p)
{
    if (p.empty()) {
        return false;
    }
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (::access(p.c_str(), X_OK) != 0) {
        return false;
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return false;
    }
    const uid_t uid = ::getuid();
    if (st.st_uid != uid && st.st_uid != 0) {
        return false;
    }
    const std::filesystem::path parent = p.parent_path();
    if (!parent.empty()) {
        struct stat dir_st{};
        if (::stat(parent.c_str(), &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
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

std::filesystem::path
current_exe_dir()
{
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    return std::filesystem::path(buf).parent_path();
}

bool
resolve_managed_daemon_command(DaemonCommand* out)
{
    if (!out) return false;

#ifndef NDEBUG
    std::error_code ec;
    if (const char* env_bin = std::getenv("CIRRUS_ICP_DAEMON"); env_bin && env_bin[0] != '\0') {
        std::filesystem::path p(env_bin);
        if (std::filesystem::is_regular_file(p, ec) && ::access(p.c_str(), X_OK) == 0) {
            out->exec_path = p.string();
            out->args = {p.string()};
            return true;
        }
    }
#endif

    const std::filesystem::path exe_dir = current_exe_dir();
    if (!exe_dir.empty()) {
        const std::filesystem::path bundled[] = {
            exe_dir / "cirrus-keychain-daemon",
            exe_dir / "icp-orion-daemon",
            exe_dir / "../libexec/cirrus/cirrus-keychain-daemon",
            exe_dir / "../lib/cirrus/cirrus-keychain-daemon",
        };
        for (const auto& candidate : bundled) {
            if (is_trusted_executable_file(candidate)) {
                out->exec_path = candidate.string();
                out->args = {candidate.string()};
                return true;
            }
        }

#ifndef NDEBUG
        // Dev workspace sibling checkout: <repo>/../iCloud-Keychain-for-Linux
        const std::filesystem::path dev_roots[] = {
            exe_dir / "../../../iCloud-Keychain-for-Linux",
            exe_dir / "../../../../iCloud-Keychain-for-Linux",
        };
        for (const auto& root : dev_roots) {
            const auto py = root / ".venv/bin/python3";
            const auto script = root / "icp_orion_daemon.py";
            if (std::filesystem::is_regular_file(py, ec) &&
                ::access(py.c_str(), X_OK) == 0 &&
                std::filesystem::is_regular_file(script, ec)) {
                out->exec_path = py.string();
                out->args = {py.string(), script.string()};
                return true;
            }
        }
#endif
    }

    const char* home = std::getenv("HOME");
    std::vector<std::filesystem::path> system_bins;
    if (home && home[0] != '\0') {
        system_bins.emplace_back(std::filesystem::path(home) / ".local/lib/cirrus/cirrus-keychain-daemon");
        system_bins.emplace_back(std::filesystem::path(home) / ".local/bin/cirrus-keychain-daemon");
        system_bins.emplace_back(std::filesystem::path(home) / ".local/bin/icp-orion-daemon");
    }
    system_bins.emplace_back("/usr/local/lib/cirrus/cirrus-keychain-daemon");
    system_bins.emplace_back("/usr/lib/cirrus/cirrus-keychain-daemon");
    system_bins.emplace_back("/usr/local/bin/cirrus-keychain-daemon");
    system_bins.emplace_back("/usr/local/bin/icp-orion-daemon");
    system_bins.emplace_back("/usr/bin/cirrus-keychain-daemon");
    system_bins.emplace_back("/usr/bin/icp-orion-daemon");

    for (const auto& candidate : system_bins) {
        if (is_trusted_executable_file(candidate)) {
            out->exec_path = candidate.string();
            out->args = {candidate.string()};
            return true;
        }
    }
    return false;
}

bool
is_socket_file_present(const std::string& path)
{
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
}

std::string
valid_xdg_runtime_dir()
{
    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir || runtime_dir[0] == '\0') {
        return {};
    }
    struct stat st{};
    if (::stat(runtime_dir, &st) == 0 && S_ISDIR(st.st_mode)) {
        return std::string(runtime_dir);
    }
    return {};
}

bool
any_shared_runtime_daemon_available()
{
    const std::string runtime_dir = valid_xdg_runtime_dir();
    if (runtime_dir.empty()) {
        return false;
    }
    const std::string keychain_sock = runtime_dir + "/icp-keychain.sock";
    if (is_socket_file_present(keychain_sock) && is_daemon_available(keychain_sock)) {
        return true;
    }
    const std::string orion_sock = runtime_dir + "/icp-orion.sock";
    if (is_socket_file_present(orion_sock) && is_daemon_available(orion_sock)) {
        return true;
    }
    return false;
}

} // namespace

bool
ensure_daemon_running(const std::string& socket_path)
{
    const std::string target_socket = socket_path.empty() ? default_socket_path() : socket_path;
    if (is_daemon_available(target_socket) || (socket_path.empty() && any_shared_runtime_daemon_available())) {
        return true;
    }

    std::lock_guard<std::mutex> lock(g_managed_daemon_mutex);
    // Double-check both icp-keychain.sock and icp-orion.sock under the lock so we
    // never spawn a duplicate daemon when one is already listening on either socket.
    if (is_daemon_available(target_socket) || (socket_path.empty() && any_shared_runtime_daemon_available())) {
        return true;
    }

    std::string spawn_socket = target_socket;
    if (socket_path.empty()) {
        const char* override_env = std::getenv("ICP_ORION_SOCKET");
        if (!override_env || override_env[0] == '\0') {
            const std::string runtime_dir = valid_xdg_runtime_dir();
            if (!runtime_dir.empty()) {
                spawn_socket = runtime_dir + "/icp-orion.sock";
            }
        }
    }

    // Reap previous child if it already exited.
    if (g_managed_daemon_pid > 0) {
        int status = 0;
        const pid_t r = ::waitpid(g_managed_daemon_pid, &status, WNOHANG);
        if (r == g_managed_daemon_pid || r < 0) {
            g_managed_daemon_pid = -1;
        }
    }

    if (g_managed_daemon_pid <= 0) {
        const auto now = std::chrono::steady_clock::now();
        if (g_has_failed_launch && (now - g_last_failed_launch) < std::chrono::seconds(60)) {
            return false;
        }

        DaemonCommand cmd;
        if (!resolve_managed_daemon_command(&cmd)) {
            g_last_failed_launch = now;
            g_has_failed_launch = true;
            return false;
        }

        const pid_t pid = ::fork();
        if (pid < 0) {
            g_last_failed_launch = now;
            g_has_failed_launch = true;
            return false;
        }
        if (pid == 0) {
            ::setsid();
            ::setenv("ICP_ORION_SOCKET", spawn_socket.c_str(), 1);
            int devnull = ::open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                ::dup2(devnull, STDIN_FILENO);
                ::dup2(devnull, STDOUT_FILENO);
                ::dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    ::close(devnull);
                }
            }
            std::vector<char*> argv;
            argv.reserve(cmd.args.size() + 1);
            for (auto& a : cmd.args) {
                argv.push_back(a.data());
            }
            argv.push_back(nullptr);
            ::execv(cmd.exec_path.c_str(), argv.data());
            ::_exit(127);
        }
        g_managed_daemon_pid = pid;
    }

    // Wait briefly (up to 2s) for the sidecar socket to become ready using
    // exponential backoff (10ms -> 20ms -> 40ms -> 80ms -> 100ms cap).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    std::chrono::milliseconds backoff{10};
    constexpr std::chrono::milliseconds kMaxBackoff{100};
    while (true) {
        if (is_daemon_available(spawn_socket) || (socket_path.empty() && any_shared_runtime_daemon_available())) {
            return true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const auto sleep_for = (backoff < remaining) ? backoff : remaining;
        if (sleep_for.count() <= 0) {
            break;
        }
        std::this_thread::sleep_for(sleep_for);
        backoff = (backoff * 2 < kMaxBackoff) ? (backoff * 2) : kMaxBackoff;
    }
    return is_daemon_available(spawn_socket) || (socket_path.empty() && any_shared_runtime_daemon_available());
}

void
shutdown_managed_daemon()
{
    std::lock_guard<std::mutex> lock(g_managed_daemon_mutex);
    if (g_managed_daemon_pid <= 0) {
        return;
    }
    ::kill(g_managed_daemon_pid, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
    while (std::chrono::steady_clock::now() < deadline) {
        int status = 0;
        if (::waitpid(g_managed_daemon_pid, &status, WNOHANG) == g_managed_daemon_pid) {
            g_managed_daemon_pid = -1;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::kill(g_managed_daemon_pid, SIGKILL);
    int status = 0;
    ::waitpid(g_managed_daemon_pid, &status, 0);
    g_managed_daemon_pid = -1;
}

std::string
format_security_summary(const Status& status)
{
    if (!status.connected) {
        return "Keychain helper not running";
    }
    if (status.security_backend == "tpm2") {
        return "Protected by TPM 2.0 hardware enclave";
    }
    if (status.security_backend == "apple_sep") {
        return "Protected by Apple Secure Enclave (SEP)";
    }
    if (status.security_backend == "secret_service") {
        if (status.tpm_available) {
            return "OS Login Keyring · TPM 2.0 detected (grant /dev/tpmrm0 access to enable)";
        }
        if (status.sep_available) {
            return "OS Login Keyring · Apple SEP detected";
        }
        return "Protected by OS Login Keyring (Secret Service)";
    }
    if (status.security_backend == "keyctl") {
        return "Protected by Linux Kernel Keyring";
    }
    if (status.security_backend == "keyfile") {
        if (status.tpm_available) {
            return "Local 0600 keyfile · TPM 2.0 detected (grant /dev/tpmrm0 access to enable)";
        }
        return "Local encrypted keyfile (0600)";
    }
    if (!status.security_detail.empty()) {
        return status.security_detail;
    }
    return "Encrypted local vault";
}

std::string
default_socket_path()
{
    const char* override_env = std::getenv("ICP_ORION_SOCKET");
    if (override_env && override_env[0] != '\0') {
        return std::string(override_env);
    }

    const std::string runtime_dir = valid_xdg_runtime_dir();
    if (!runtime_dir.empty()) {
        const std::string keychain_sock = runtime_dir + "/icp-keychain.sock";
        const std::string orion_sock = runtime_dir + "/icp-orion.sock";

        // Prefer whichever shared socket is actively listening (native Passwords app or Cirrus).
        if (is_socket_file_present(keychain_sock) && is_daemon_available(keychain_sock)) {
            return keychain_sock;
        }
        if (is_socket_file_present(orion_sock) && is_daemon_available(orion_sock)) {
            return orion_sock;
        }
        if (is_socket_file_present(keychain_sock)) {
            return keychain_sock;
        }
        return orion_sock;
    }

    return std::string("/tmp/icp-orion-") + std::to_string(static_cast<unsigned long>(::getuid())) + ".sock";
}

bool
is_daemon_available(const std::string& socket_path)
{
    const std::string path = socket_path.empty() ? default_socket_path() : socket_path;
    ScopedFd sock(connect_unix_socket(path, kFastConnectTimeoutMs));
    return sock.fd >= 0;
}

Status
get_status(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"status"})", socket_path, kFastIoTimeoutMs));
}

QueryReply
query(const std::string& authority, const std::string& socket_path)
{
    std::string domain = authority;
    for (char& ch : domain) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    if (!domain.empty() && domain.front() == '[') {
        const auto close = domain.find(']');
        if (close != std::string::npos) {
            domain.resize(close + 1);
        }
    } else {
        const auto colon = domain.find(':');
        if (colon != std::string::npos && domain.rfind(':') == colon) {
            domain.resize(colon);
        }
    }
    while (!domain.empty() && domain.back() == '.') {
        domain.pop_back();
    }

    // Native Rust icp-keychaind expects "domain", while older Python daemons accepted "authority".
    // Sending both ensures full compatibility across both daemons.
    std::string req = R"({"op":"query","domain":)";
    append_json_string(req, domain);
    req.append(R"(,"authority":)");
    append_json_string(req, authority);
    req.push_back('}');
    return parse_query_reply(rpc_call(req, socket_path, kAuthIoTimeoutMs));
}

QueryReply
list_all(const std::string& socket_path)
{
    return parse_query_reply(rpc_call(R"({"op":"list_all"})", socket_path, kAuthIoTimeoutMs));
}

Status
sync_now(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"sync_now"})", socket_path, kNetworkIoTimeoutMs));
}

Status
set_config(bool require_auth, int32_t auto_sync_minutes, const std::string& socket_path)
{
    std::string req = R"({"op":"set_config","require_auth":)";
    req.append(require_auth ? "true" : "false");
    req.append(R"(,"auto_sync_minutes":)");
    req.append(std::to_string(auto_sync_minutes));
    req.push_back('}');
    return parse_status_reply(rpc_call(req, socket_path, kFastIoTimeoutMs));
}

AuthCheckReply
auth_check(const std::string& reason, const std::string& socket_path)
{
    std::string req = R"({"op":"auth_check","reason":)";
    append_json_string(req, reason);
    req.push_back('}');
    const RpcResult rpc = rpc_call(req, socket_path, kAuthIoTimeoutMs);
    AuthCheckReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("authenticated")) out.authenticated = v->as_bool();
    if (const auto* v = r.get("method")) out.method = v->as_string();
    if (const auto* v = r.get("error")) out.error = v->as_string();
    return out;
}

LoginReply
login_start(const std::string& apple_id, const std::string& password, const std::string& socket_path)
{
    std::string req = R"({"op":"login_start","apple_id":)";
    append_json_string(req, apple_id);
    req.append(R"(,"password":)");
    append_json_string(req, password);
    req.push_back('}');
    return parse_login_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

LoginReply
login_2fa(const std::string& code, const std::string& socket_path)
{
    std::string req = R"({"op":"login_2fa","code":)";
    append_json_string(req, code);
    req.push_back('}');
    return parse_login_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

LoginReply
login_passcode(
    const std::string& passcode,
    int32_t bottle_index,
    bool confirm_irreversible,
    const std::string& socket_path)
{
    std::string req = R"({"op":"login_passcode","passcode":)";
    append_json_string(req, passcode);
    req.append(R"(,"bottle_index":)");
    req.append(std::to_string(bottle_index));
    req.append(R"(,"confirm_irreversible":)");
    req.append(confirm_irreversible ? "true" : "false");
    req.push_back('}');
    return parse_login_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

Status
login_cancel(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"login_cancel"})", socket_path, kFastIoTimeoutMs));
}

Status
logout(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"logout"})", socket_path, kFastIoTimeoutMs));
}

namespace {

PasswordWriteReply
parse_password_write_reply(const RpcResult& rpc)
{
    PasswordWriteReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        out.error = rpc.connected
            ? "Invalid response from iCloud Keychain daemon"
            : "Could not connect to iCloud Keychain daemon";
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("auth_required")) out.auth_required = v->as_bool();
    if (const auto* v = r.get("error")) out.error = v->as_string();
    if (const auto* v = r.get("uuid")) out.uuid = v->as_string();
    if (const auto* v = r.get("etag")) out.etag = v->as_string();
    if (const auto* c = r.get("credential"); c && c->type == JsonValue::Type::Object) {
        if (const auto* v = c->get("url")) out.credential.url = v->as_string();
        if (const auto* v = c->get("domain")) out.credential.domain = v->as_string();
        if (const auto* v = c->get("username")) out.credential.username = v->as_string();
        if (const auto* v = c->get("password")) out.credential.password = v->as_string();
        if (const auto* v = c->get("title")) out.credential.title = v->as_string();
        if (const auto* v = c->get("group")) out.credential.group = v->as_string();
        if (const auto* v = c->get("record_uuid")) out.credential.record_uuid = v->as_string();
        if (const auto* v = c->get("etag")) out.credential.etag = v->as_string();
    }
    return out;
}

PasskeyCreateReply
parse_passkey_create_reply(const RpcResult& rpc)
{
    PasskeyCreateReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        out.error = rpc.connected
            ? "Invalid response from iCloud Keychain daemon"
            : "Could not connect to iCloud Keychain daemon";
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("auth_required")) out.auth_required = v->as_bool();
    if (const auto* v = r.get("error")) out.error = v->as_string();
    if (const auto* v = r.get("uuid")) out.uuid = v->as_string();
    if (const auto* v = r.get("etag")) out.etag = v->as_string();
    if (const auto* reg = r.get("registration"); reg && reg->type == JsonValue::Type::Object) {
        if (const auto* v = reg->get("credentialId")) out.credential_id = v->as_string();
        if (const auto* v = reg->get("attestationObject")) out.attestation_object = v->as_string();
        if (const auto* v = reg->get("authenticatorData")) out.authenticator_data = v->as_string();
        if (const auto* v = reg->get("publicKey")) out.public_key = v->as_string();
        if (const auto* v = reg->get("publicKeyAlgorithm")) out.public_key_algorithm = v->as_int32(-7);
        if (const auto* arr = reg->get("transports"); arr && arr->type == JsonValue::Type::Array) {
            for (const auto& elem : arr->array_val) {
                std::string t = elem.as_string();
                if (!t.empty()) {
                    out.transports.push_back(std::move(t));
                }
            }
        }
    }
    return out;
}

} // namespace

PasswordWriteReply
create_password(
    const std::string& domain,
    const std::string& username,
    const std::string& password,
    const std::string& title,
    const std::string& socket_path)
{
    std::string req = R"({"op":"create_password","domain":)";
    append_json_string(req, domain);
    req.append(R"(,"username":)");
    append_json_string(req, username);
    req.append(R"(,"password":)");
    append_json_string(req, password);
    if (!title.empty()) {
        req.append(R"(,"title":)");
        append_json_string(req, title);
    }
    req.push_back('}');
    return parse_password_write_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

PasswordWriteReply
update_password(
    const std::string& uuid,
    const std::string& expected_etag,
    const std::string& domain,
    const std::string& username,
    const std::string& password,
    const std::string& title,
    const std::string& socket_path)
{
    std::string req = R"({"op":"update_password","uuid":)";
    append_json_string(req, uuid);
    req.append(R"(,"expected_etag":)");
    append_json_string(req, expected_etag);
    if (!domain.empty()) {
        req.append(R"(,"domain":)");
        append_json_string(req, domain);
    }
    req.append(R"(,"username":)");
    append_json_string(req, username);
    req.append(R"(,"password":)");
    append_json_string(req, password);
    if (!title.empty()) {
        req.append(R"(,"title":)");
        append_json_string(req, title);
    }
    req.push_back('}');
    return parse_password_write_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

PasswordWriteReply
delete_password(
    const std::string& uuid,
    const std::string& expected_domain,
    const std::string& socket_path)
{
    std::string req = R"({"op":"delete_password","uuid":)";
    append_json_string(req, uuid);
    req.append(R"(,"expected_domain":)");
    append_json_string(req, expected_domain);
    req.push_back('}');
    return parse_password_write_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

PasskeyCreateReply
create_passkey(
    const std::string& rp_id,
    const std::string& user_handle_b64url,
    const std::string& user_name,
    const std::string& display_name,
    const std::string& socket_path)
{
    std::string req = R"({"op":"create_passkey","rp_id":)";
    append_json_string(req, rp_id);
    req.append(R"(,"user_handle":)");
    append_json_string(req, user_handle_b64url);
    req.append(R"(,"user_name":)");
    append_json_string(req, user_name);
    req.append(R"(,"display_name":)");
    append_json_string(req, display_name);
    req.push_back('}');
    return parse_passkey_create_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

} // namespace orion::icp
