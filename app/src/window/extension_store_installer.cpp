#include "window/extension_store_installer.h"

#include <adwaita.h>
#include <glib.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <common/src/uuid.h>
#include <core/core_api.h>
#include <core/downloader.h>
#include <core/webextensions/install_source.h>
#include <core/webextensions/package_inspector.h>
#include <rfl/json.hpp>

#include "app.h"
#include "util/ref_util.h"
#include "window/add_web_extension_dialog.h"

namespace orion::gtk {

namespace {

constexpr uintmax_t kMaxAmoJsonBytes = 2u * 1024u * 1024u;
constexpr uintmax_t kMaxExtensionPackageBytes = 200u * 1024u * 1024u;
constexpr size_t kMaxUrlLength = 2048;
constexpr size_t kMaxSlugLength = 128;

std::string
to_lower_ascii(std::string_view value)
{
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string_view
trim_ascii(std::string_view value)
{
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.remove_suffix(1);
    }
    return value;
}

bool
ends_with_ci(std::string_view value, std::string_view suffix)
{
    if (value.size() < suffix.size()) {
        return false;
    }
    const size_t offset = value.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(value[offset + i]))
            != std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool
has_control_or_whitespace(std::string_view s)
{
    for (unsigned char c : s) {
        if (c <= 0x20 || c == 0x7F) {
            return true;
        }
    }
    return false;
}

bool
is_valid_chrome_id_strict(std::string_view id)
{
    if (id.size() != 32) {
        return false;
    }
    for (char c : id) {
        if (c < 'a' || c > 'p') {
            return false;
        }
    }
    return true;
}

bool
is_valid_amo_slug_strict(std::string_view slug)
{
    if (slug.empty() || slug.size() > kMaxSlugLength) {
        return false;
    }
    if (slug == "." || slug == ".." || slug.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : slug) {
        const bool ok =
            (c >= 'A' && c <= 'Z')
            || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9')
            || c == '.'
            || c == '_'
            || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool
is_safe_url_path_chars(std::string_view path)
{
    if (path.empty() || path.front() != '/') {
        return false;
    }
    if (path.find("..") != std::string_view::npos || path.find('\\') != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : path) {
        if (c <= 0x20 || c >= 0x7F) {
            return false;
        }
        const bool allowed =
            (c >= 'A' && c <= 'Z')
            || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9')
            || c == '-' || c == '.' || c == '_' || c == '~'
            || c == '/' || c == ':' || c == '@' || c == '!'
            || c == '$' || c == '&' || c == '\'' || c == '('
            || c == ')' || c == '*' || c == '+' || c == ','
            || c == ';' || c == '=' || c == '%';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

struct ParsedUrl {
    std::string scheme;
    std::string host;
    int port = -1;
    std::string path;
    std::string query;
};

bool
parse_strict_http_url(const std::string& url, ParsedUrl* out)
{
    if (url.empty() || url.size() > kMaxUrlLength || has_control_or_whitespace(url)) {
        return false;
    }

    GError* err = nullptr;
    GUri* uri = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, &err);
    if (err) {
        g_error_free(err);
    }
    if (!uri) {
        return false;
    }
    defer([uri] { g_uri_unref(uri); });

    const char* raw_scheme = g_uri_get_scheme(uri);
    const char* raw_host = g_uri_get_host(uri);
    const char* raw_userinfo = g_uri_get_userinfo(uri);
    const char* raw_path = g_uri_get_path(uri);
    const char* raw_query = g_uri_get_query(uri);

    if (!raw_scheme || !raw_host || !*raw_host || raw_userinfo != nullptr) {
        return false;
    }

    std::string scheme = to_lower_ascii(raw_scheme);
    std::string host = to_lower_ascii(raw_host);
    if (scheme != "https" && scheme != "http") {
        return false;
    }

    std::string path = raw_path ? std::string(raw_path) : std::string("/");
    if (!is_safe_url_path_chars(path)) {
        return false;
    }

    std::string query = raw_query ? std::string(raw_query) : std::string();
    if (has_control_or_whitespace(query)) {
        return false;
    }

    if (out) {
        out->scheme = std::move(scheme);
        out->host = std::move(host);
        out->port = g_uri_get_port(uri);
        out->path = std::move(path);
        out->query = std::move(query);
    }
    return true;
}

bool
is_valid_amo_download_url(const std::string& url)
{
    ParsedUrl parsed{};
    if (!parse_strict_http_url(url, &parsed)) {
        return false;
    }
    if (parsed.scheme != "https") {
        return false;
    }
    if (parsed.port != -1 && parsed.port != 443) {
        return false;
    }
    const bool allowed_host =
        parsed.host == "addons.mozilla.org"
        || parsed.host == "cdn.mozilla.net"
        || parsed.host == "addons.cdn.mozilla.net";
    if (!allowed_host) {
        return false;
    }
    return is_safe_url_path_chars(parsed.path);
}

bool
is_valid_direct_package_url(const std::string& url)
{
    ParsedUrl parsed{};
    if (!parse_strict_http_url(url, &parsed)) {
        return false;
    }
    if (parsed.scheme == "https") {
        return true;
    }
    if (parsed.scheme == "http"
        && (parsed.host == "127.0.0.1" || parsed.host == "localhost")) {
        return true;
    }
    return false;
}

std::string
sanitize_icon_url(const std::string& raw_url)
{
    ParsedUrl parsed{};
    if (!parse_strict_http_url(raw_url, &parsed)) {
        return {};
    }
    if (parsed.scheme != "https") {
        return {};
    }
    return raw_url;
}

std::string
escape_js_string_literal(std::string_view input)
{
    std::string out;
    out.reserve(input.size() + 2);
    out.push_back('"');
    for (unsigned char c : input) {
        switch (c) {
            case '\\': out.append("\\\\"); break;
            case '"':  out.append("\\\""); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            case '<':  out.append("\\u003c"); break;
            case '>':  out.append("\\u003e"); break;
            case '&':  out.append("\\u0026"); break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

void
notify_webview_status(
    const WeakRefWrapper& webview_weak,
    const std::string& status,
    const std::string& message = "")
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    auto ref = webview_weak.lock();
    if (!ref) {
        return;
    }
    std::string js =
        "window.dispatchEvent(new CustomEvent('cirrus-store-install-status',{detail:{status:"
        + escape_js_string_literal(status)
        + ",message:"
        + escape_js_string_literal(message)
        + "}}));";
    webkit_web_view_evaluate_javascript(
        WEBKIT_WEB_VIEW(ref.get()),
        js.c_str(),
        static_cast<gssize>(js.size()),
        kStoreInstallScriptWorld,
        nullptr,
        nullptr,
        nullptr,
        nullptr);
#else
    (void)webview_weak;
    (void)status;
    (void)message;
#endif
}

void
show_store_install_alert(MainWindow* win, const std::string& title, const std::string& message)
{
    if (!win) {
        return;
    }
    AdwDialog* alert = adw_alert_dialog_new(
        title.empty() ? _("Unable to Install Extension") : title.c_str(),
        message.c_str());
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "ok", _("OK"));
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "ok");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert), "ok");
    adw_dialog_present(alert, GTK_WIDGET(win));
}

void
remove_file_quietly(const std::string& path)
{
    if (path.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

std::optional<std::filesystem::path>
ensure_secure_ext_download_dir()
{
    const char* cache_dir = g_get_user_cache_dir();
    if (!cache_dir || !*cache_dir) {
        return std::nullopt;
    }
    std::filesystem::path dir = std::filesystem::path(cache_dir) / "cirrus" / "ext-downloads";
    if (g_mkdir_with_parents(dir.c_str(), 0700) != 0) {
        orion::log_error("StoreInstaller: failed to create download directory %s", dir.c_str());
        return std::nullopt;
    }
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(dir, ec);
    if (ec || std::filesystem::is_symlink(st) || !std::filesystem::is_directory(st)) {
        orion::log_error("StoreInstaller: unsafe download directory %s", dir.c_str());
        return std::nullopt;
    }
    return dir;
}

std::string
choose_package_suffix(const std::string& url, std::optional<orion::ExtensionType> type_hint)
{
    if (type_hint) {
        if (*type_hint == orion::ExtensionType::firefox) {
            return ".xpi";
        }
        if (*type_hint == orion::ExtensionType::chrome) {
            return ".crx";
        }
    }
    ParsedUrl parsed{};
    if (parse_strict_http_url(url, &parsed)) {
        if (ends_with_ci(parsed.path, ".xpi")) {
            return ".xpi";
        }
        if (ends_with_ci(parsed.path, ".crx")) {
            return ".crx";
        }
        if (ends_with_ci(parsed.path, ".zip")) {
            return ".zip";
        }
    }
    return ".crx";
}

void
release_downloader_on_idle(std::shared_ptr<orion::Downloader> downloader)
{
    auto* holder = new std::shared_ptr<orion::Downloader>(std::move(downloader));
    g_idle_add_full(
        G_PRIORITY_DEFAULT,
        [](gpointer user_data) -> gboolean {
            auto* dl = static_cast<std::shared_ptr<orion::Downloader>*>(user_data);
            if (*dl) {
                (*dl)->set_finished_cb(nullptr);
                (*dl)->set_progress_cb(nullptr);
            }
            return G_SOURCE_REMOVE;
        },
        holder,
        [](gpointer user_data) {
            delete static_cast<std::shared_ptr<orion::Downloader>*>(user_data);
        });
}

const rfl::Generic*
find_json_field(const rfl::Object<rfl::Generic>& obj, std::string_view key)
{
    for (const auto& [k, v] : obj) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

std::string
get_json_string(const rfl::Object<rfl::Generic>& obj, std::string_view key)
{
    const rfl::Generic* field = find_json_field(obj, key);
    if (!field) {
        return {};
    }
    if (const auto* s = std::get_if<std::string>(&field->variant())) {
        return *s;
    }
    return {};
}

const rfl::Object<rfl::Generic>*
get_json_object(const rfl::Object<rfl::Generic>& obj, std::string_view key)
{
    const rfl::Generic* field = find_json_field(obj, key);
    if (!field) {
        return nullptr;
    }
    return std::get_if<rfl::Object<rfl::Generic>>(&field->variant());
}

std::string
extract_amo_localized_name(const rfl::Object<rfl::Generic>& root)
{
    const rfl::Generic* name_field = find_json_field(root, "name");
    if (!name_field) {
        return {};
    }
    if (const auto* s = std::get_if<std::string>(&name_field->variant())) {
        return *s;
    }
    if (const auto* map_obj = std::get_if<rfl::Object<rfl::Generic>>(&name_field->variant())) {
        const std::string en_us = get_json_string(*map_obj, "en-US");
        if (!en_us.empty()) {
            return en_us;
        }
        const std::string en = get_json_string(*map_obj, "en");
        if (!en.empty()) {
            return en;
        }
        for (const auto& [_, val] : *map_obj) {
            if (const auto* first_str = std::get_if<std::string>(&val.variant())) {
                if (!first_str->empty()) {
                    return *first_str;
                }
            }
        }
    }
    return {};
}

struct StoreInstallMetadata {
    std::string display_name;
    std::string icon_url;
    std::string web_ext_id;
    std::string gecko_id;
    std::string version;
    std::optional<orion::ExtensionType> type_hint;
};

const char*
extension_type_to_string(orion::ExtensionType type)
{
    switch (type) {
        case orion::ExtensionType::chrome:  return "chrome";
        case orion::ExtensionType::firefox: return "firefox";
        case orion::ExtensionType::safari:  return "safari";
        case orion::ExtensionType::gresources:
        case orion::ExtensionType::not_set:
            break;
    }
    return nullptr;
}

class StoreExtensionInstallSource final : public WebExtensions::WebExtensionInstallSource {
public:
    StoreExtensionInstallSource(
        orion::CoreApi* api,
        WebExtensions::ExtensionInfo extension,
        std::string filepath,
        std::optional<orion::ExtensionType> type_hint)
        : m_api(api)
        , m_extension(std::move(extension))
        , m_filepath(std::move(filepath))
        , m_type_hint(type_hint)
    {
    }

    void
    install(orion::ProfileId profile_id, InstallCompletionHandler completion_handler) override
    {
        const WebExtensions::ExtensionPackageInspection inspection =
            WebExtensions::inspect_extension_package(m_filepath);
        orion::InstallExtensionQuery query{};
        query.profile_id = profile_id;
        query.sku = m_api->internal_store().get_extension_sku(m_extension);
        query.type = m_api->internal_store().get_extension_type(m_extension);
        if (query.type == orion::ExtensionType::not_set && m_type_hint) {
            query.type = *m_type_hint;
        }
        if (query.type == orion::ExtensionType::not_set && inspection.ok()) {
            query.type = inspection.detected_type;
        }
        query.file_path = m_filepath;
        query.name = m_extension.displayName.value_or("");
        if (query.name.empty() && inspection.ok()) {
            query.name = inspection.name;
        }
        query.description = m_extension.info.value_or("");
        if (query.description.empty() && inspection.ok()) {
            query.description = inspection.description;
        }
        query.version = m_extension.version.value_or("");
        if (query.version.empty() && inspection.ok()) {
            query.version = inspection.version;
        }
        query.has_options = inspection.ok() && inspection.has_options;
        query.icon_ref = m_extension.iconURL.value_or("");
        m_api->install_extension(std::move(query), std::move(completion_handler));
    }

    std::string
    file_path() const override
    {
        return m_filepath;
    }

private:
    orion::CoreApi* m_api;
    WebExtensions::ExtensionInfo m_extension;
    std::string m_filepath;
    std::optional<orion::ExtensionType> m_type_hint;
};

struct PendingStoreDialogContext {
    WeakRefWrapper win_weak;
    WeakRefWrapper webview_weak;
    std::string file_path;
};

void
on_store_install_dialog_closed(AddWebExtensionDialog* dialog, gpointer user_data)
{
    auto* ctx = static_cast<PendingStoreDialogContext*>(user_data);
    const int response = add_web_extension_dialog_response(dialog);
    if (response != GTK_RESPONSE_OK) {
        remove_file_quietly(ctx->file_path);
        notify_webview_status(ctx->webview_weak, "cancelled");
        return;
    }

    auto win_ref = ctx->win_weak.lock();
    if (!win_ref) {
        remove_file_quietly(ctx->file_path);
        notify_webview_status(ctx->webview_weak, "error", "Browser window was closed.");
        return;
    }

    MainWindow* win = MAIN_WINDOW(win_ref.get());
    std::shared_ptr<WebExtensions::WebExtensionInstallSource> source =
        add_web_extension_dialog_source(dialog);
    if (!source) {
        remove_file_quietly(ctx->file_path);
        notify_webview_status(ctx->webview_weak, "error", "Install source is missing.");
        return;
    }

    const std::string file_path = ctx->file_path;
    WeakRefWrapper win_weak = ctx->win_weak;
    WeakRefWrapper webview_weak = ctx->webview_weak;

    source->install(
        main_window_get_current_profile_id(win),
        [file_path, win_weak, webview_weak](orion::InstallExtensionReply reply) {
            if (reply.err) {
                remove_file_quietly(file_path);
                const std::string err_msg = reply.err.message();
                const bool already_installed =
                    to_lower_ascii(err_msg).find("already installed") != std::string::npos;
                if (already_installed) {
                    orion::log_debug("StoreInstaller: extension already installed (%s)", err_msg.c_str());
                    notify_webview_status(webview_weak, "installed", "Extension is already installed.");
                    if (auto ref = win_weak.lock()) {
                        show_store_install_alert(
                            MAIN_WINDOW(ref.get()),
                            _("Extension Already Installed"),
                            _("This extension is already installed in the current profile."));
                    }
                    return;
                }
                orion::log_error("StoreInstaller: failed to install %s: %s", file_path.c_str(), err_msg.c_str());
                notify_webview_status(webview_weak, "error", err_msg);
                if (auto ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(ref.get()),
                        _("Extension Installation Failed"),
                        err_msg);
                }
                return;
            }
            orion::log_debug(
                "StoreInstaller: installed extension {%s} from %s",
                reply.id.value.c_str(),
                file_path.c_str());
            notify_webview_status(webview_weak, "installed");
        });
}

void
download_and_present_extension_package(
    MainWindow* win,
    WebKitWebView* webview,
    const std::string& url,
    StoreInstallMetadata meta)
{
    WeakRefWrapper win_weak(win);
    WeakRefWrapper webview_weak(webview);

    if (!win || !global_core_api) {
        notify_webview_status(webview_weak, "error", "Browser is not ready.");
        return;
    }

    if (!is_valid_direct_package_url(url)) {
        orion::log_warning("StoreInstaller: rejected disallowed package URL: %s", url.c_str());
        notify_webview_status(webview_weak, "error", "Disallowed download URL.");
        show_store_install_alert(
            win,
            _("Blocked Extension Download"),
            _("Extensions can only be downloaded over HTTPS."));
        return;
    }

    auto download_dir = ensure_secure_ext_download_dir();
    if (!download_dir) {
        notify_webview_status(webview_weak, "error", "Could not prepare download directory.");
        show_store_install_alert(
            win,
            _("Unable to Download Extension"),
            _("Could not prepare a secure temporary download directory."));
        return;
    }

    const std::string suffix = choose_package_suffix(url, meta.type_hint);
    const std::string target_path = (*download_dir / (orion::generate_uuid_v4() + suffix)).string();

    auto downloader = global_core_api->create_downloader();
    if (!downloader) {
        notify_webview_status(webview_weak, "error", "Downloader unavailable.");
        show_store_install_alert(
            win,
            _("Unable to Download Extension"),
            _("The network downloader is unavailable."));
        return;
    }

    notify_webview_status(webview_weak, "downloading");

    downloader->set_overwrite_existing(true);
    downloader->set_target_path(target_path);
    downloader->set_uri(url);
    downloader->set_finished_cb(
        [guard = downloader, win_weak, webview_weak, target_path, url, meta = std::move(meta)]
        (orion::Error err) mutable {
            release_downloader_on_idle(std::move(guard));

            if (err) {
                remove_file_quietly(target_path);
                orion::log_warning(
                    "StoreInstaller: download failed for %s: %s",
                    url.c_str(),
                    err.message().c_str());
                notify_webview_status(webview_weak, "error", err.message());
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        _("Extension Download Failed"),
                        err.message());
                }
                return;
            }

            std::error_code fs_ec;
            const auto file_size = std::filesystem::file_size(target_path, fs_ec);
            if (fs_ec || file_size == 0 || file_size > kMaxExtensionPackageBytes) {
                remove_file_quietly(target_path);
                const std::string msg = file_size > kMaxExtensionPackageBytes
                    ? _("The downloaded extension package exceeds the maximum allowed size.")
                    : _("The downloaded extension package was empty.");
                orion::log_warning("StoreInstaller: invalid package size for %s", url.c_str());
                notify_webview_status(webview_weak, "error", msg);
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        _("Invalid Extension Package"),
                        msg);
                }
                return;
            }

            const WebExtensions::ExtensionPackageInspection inspection =
                WebExtensions::inspect_extension_package(target_path);
            if (!inspection.ok()) {
                remove_file_quietly(target_path);
                orion::log_warning(
                    "StoreInstaller: rejected package %s: %s",
                    target_path.c_str(),
                    inspection.error_message.c_str());
                notify_webview_status(webview_weak, "error", inspection.error_message);
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        inspection.error_title,
                        inspection.error_message);
                }
                return;
            }

            auto win_ref = win_weak.lock();
            if (!win_ref) {
                remove_file_quietly(target_path);
                return;
            }
            MainWindow* active_win = MAIN_WINDOW(win_ref.get());

            const orion::ExtensionType resolved_type =
                (meta.type_hint && *meta.type_hint != orion::ExtensionType::not_set)
                    ? *meta.type_hint
                    : inspection.detected_type;

            WebExtensions::ExtensionInfo ext_info{};
            const std::string resolved_name =
                !meta.display_name.empty() ? meta.display_name : inspection.name;
            ext_info.displayName = resolved_name;
            ext_info.name = resolved_name;
            if (!inspection.description.empty()) {
                ext_info.info = inspection.description;
            }
            const std::string resolved_version =
                !inspection.version.empty() ? inspection.version : meta.version;
            if (!resolved_version.empty()) {
                ext_info.version = resolved_version;
            }
            ext_info.installURL = url;
            if (!meta.icon_url.empty()) {
                ext_info.iconURL = meta.icon_url;
            }
            if (!meta.web_ext_id.empty()) {
                ext_info.webExtID = meta.web_ext_id;
            }
            if (!meta.gecko_id.empty()) {
                ext_info.geckoId = meta.gecko_id;
            }
            if (const char* type_str = extension_type_to_string(resolved_type)) {
                ext_info.webExtType = std::string(type_str);
            }

            std::shared_ptr<WebExtensions::WebExtensionInstallSource> source =
                std::make_shared<StoreExtensionInstallSource>(
                    global_core_api.get(),
                    ext_info,
                    target_path,
                    resolved_type);

            AdwDialog* dialog = add_web_extension_dialog_new(ext_info, source);
            auto* ctx = new PendingStoreDialogContext{
                .win_weak = win_weak,
                .webview_weak = webview_weak,
                .file_path = target_path,
            };
            g_signal_connect_data(
                dialog,
                "closed",
                G_CALLBACK(on_store_install_dialog_closed),
                ctx,
                [](gpointer data, GClosure*) {
                    delete static_cast<PendingStoreDialogContext*>(data);
                },
                G_CONNECT_DEFAULT);

            notify_webview_status(webview_weak, "ready");
            adw_dialog_present(dialog, GTK_WIDGET(active_win));
        });

    downloader->start_download();
}

void
fetch_amo_metadata_and_install(
    MainWindow* win,
    WebKitWebView* webview,
    const std::string& slug,
    StoreInstallMetadata meta)
{
    WeakRefWrapper win_weak(win);
    WeakRefWrapper webview_weak(webview);

    if (!win || !global_core_api) {
        notify_webview_status(webview_weak, "error", "Browser is not ready.");
        return;
    }

    if (!is_valid_amo_slug_strict(slug)) {
        orion::log_warning("StoreInstaller: invalid AMO slug rejected: %s", slug.c_str());
        notify_webview_status(webview_weak, "error", "Invalid Firefox Add-on identifier.");
        return;
    }

    auto download_dir = ensure_secure_ext_download_dir();
    if (!download_dir) {
        notify_webview_status(webview_weak, "error", "Could not prepare download directory.");
        return;
    }

    const std::string api_url = "https://addons.mozilla.org/api/v5/addons/addon/" + slug + "/";
    const std::string json_path = (*download_dir / (orion::generate_uuid_v4() + ".amo.json")).string();

    auto downloader = global_core_api->create_downloader();
    if (!downloader) {
        notify_webview_status(webview_weak, "error", "Downloader unavailable.");
        return;
    }

    notify_webview_status(webview_weak, "downloading");

    downloader->set_overwrite_existing(true);
    downloader->set_target_path(json_path);
    downloader->set_uri(api_url);
    downloader->add_header("Accept", "application/json");
    downloader->set_finished_cb(
        [guard = downloader, win_weak, webview_weak, json_path, slug, api_url, meta = std::move(meta)]
        (orion::Error err) mutable {
            release_downloader_on_idle(std::move(guard));
            defer([json_path] { remove_file_quietly(json_path); });

            if (err) {
                orion::log_warning(
                    "StoreInstaller: AMO API lookup failed for %s: %s",
                    slug.c_str(),
                    err.message().c_str());
                notify_webview_status(webview_weak, "error", err.message());
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        _("Unable to Fetch Firefox Add-on"),
                        err.message());
                }
                return;
            }

            std::error_code fs_ec;
            const auto json_size = std::filesystem::file_size(json_path, fs_ec);
            if (fs_ec || json_size == 0 || json_size > kMaxAmoJsonBytes) {
                notify_webview_status(webview_weak, "error", "Invalid AMO API response size.");
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        _("Unable to Fetch Firefox Add-on"),
                        _("Mozilla Add-ons returned an unexpected response."));
                }
                return;
            }

            gchar* raw_bytes = nullptr;
            gsize raw_len = 0;
            GError* read_err = nullptr;
            if (!g_file_get_contents(json_path.c_str(), &raw_bytes, &raw_len, &read_err)) {
                if (read_err) {
                    g_error_free(read_err);
                }
                notify_webview_status(webview_weak, "error", "Failed to read AMO API response.");
                return;
            }
            defer([raw_bytes] { g_free(raw_bytes); });

            std::string json_str(raw_bytes, raw_len);
            auto parsed = rfl::json::read<rfl::Generic>(json_str);
            if (!parsed) {
                orion::log_warning("StoreInstaller: failed to parse AMO JSON for %s", slug.c_str());
                notify_webview_status(webview_weak, "error", "Failed to parse AMO metadata.");
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        _("Unable to Fetch Firefox Add-on"),
                        _("Could not parse metadata returned by Mozilla Add-ons."));
                }
                return;
            }

            const auto* root_obj = std::get_if<rfl::Object<rfl::Generic>>(&parsed->variant());
            if (!root_obj) {
                notify_webview_status(webview_weak, "error", "Unexpected AMO JSON format.");
                return;
            }

            std::string xpi_url;
            if (const auto* current_ver = get_json_object(*root_obj, "current_version")) {
                if (meta.version.empty()) {
                    meta.version = get_json_string(*current_ver, "version");
                }
                if (const auto* file_obj = get_json_object(*current_ver, "file")) {
                    xpi_url = get_json_string(*file_obj, "url");
                }
                if (xpi_url.empty()) {
                    if (const rfl::Generic* files_field = find_json_field(*current_ver, "files")) {
                        if (const auto* files_arr = std::get_if<rfl::Generic::Array>(&files_field->variant())) {
                            if (!files_arr->empty()) {
                                if (const auto* first_file =
                                        std::get_if<rfl::Object<rfl::Generic>>(&(*files_arr)[0].variant())) {
                                    xpi_url = get_json_string(*first_file, "url");
                                }
                            }
                        }
                    }
                }
            }

            const std::string guid = get_json_string(*root_obj, "guid");
            if (!guid.empty()) {
                meta.gecko_id = guid;
            } else if (meta.gecko_id.empty()) {
                meta.gecko_id = "amo:" + slug;
            }

            if (meta.display_name.empty()) {
                meta.display_name = extract_amo_localized_name(*root_obj);
            }
            if (meta.icon_url.empty()) {
                meta.icon_url = sanitize_icon_url(get_json_string(*root_obj, "icon_url"));
            }

            if (!is_valid_amo_download_url(xpi_url)) {
                orion::log_warning(
                    "StoreInstaller: AMO API returned invalid/disallowed XPI URL for %s: %s",
                    slug.c_str(),
                    xpi_url.c_str());
                notify_webview_status(webview_weak, "error", "No valid download URL found on Mozilla Add-ons.");
                if (auto win_ref = win_weak.lock()) {
                    show_store_install_alert(
                        MAIN_WINDOW(win_ref.get()),
                        _("Unable to Fetch Firefox Add-on"),
                        _("Mozilla Add-ons did not provide a valid HTTPS download package for this extension."));
                }
                return;
            }

            auto win_ref = win_weak.lock();
            if (!win_ref) {
                return;
            }
            auto wv_ref = webview_weak.lock();
            WebKitWebView* active_wv = wv_ref ? reinterpret_cast<WebKitWebView*>(wv_ref.get()) : nullptr;

            meta.type_hint = orion::ExtensionType::firefox;
            download_and_present_extension_package(
                MAIN_WINDOW(win_ref.get()),
                active_wv,
                xpi_url,
                std::move(meta));
        });

    downloader->start_download();
}

} // namespace

bool
is_extension_package_url_or_mime(const std::string& url, const std::string& mime_type)
{
    if (!mime_type.empty()) {
        std::string_view mime_sv = mime_type;
        const size_t semi = mime_sv.find(';');
        if (semi != std::string_view::npos) {
            mime_sv = mime_sv.substr(0, semi);
        }
        const std::string mime_lower = to_lower_ascii(trim_ascii(mime_sv));
        if (mime_lower == "application/x-chrome-extension"
            || mime_lower == "application/x-xpinstall") {
            return true;
        }
    }

    if (url.empty()) {
        return false;
    }

    std::string_view stripped = trim_ascii(url);
    const size_t cut = stripped.find_first_of("?#");
    if (cut != std::string_view::npos) {
        stripped = stripped.substr(0, cut);
    }

    std::string_view path = stripped;
    const size_t scheme_sep = stripped.find("://");
    if (scheme_sep != std::string_view::npos) {
        const size_t path_start = stripped.find('/', scheme_sep + 3);
        if (path_start == std::string_view::npos) {
            return false;
        }
        path = stripped.substr(path_start);
    }

    return ends_with_ci(path, ".crx") || ends_with_ci(path, ".xpi");
}

void
handle_store_install_message(
    MainWindow* win,
    WebKitWebView* webview,
    const std::string& json_payload)
{
    WeakRefWrapper webview_weak(webview);

    if (!win || json_payload.empty() || json_payload.size() > 16384) {
        notify_webview_status(webview_weak, "error", "Invalid install payload.");
        return;
    }

    auto parsed = rfl::json::read<rfl::Generic>(json_payload);
    if (!parsed) {
        orion::log_warning("StoreInstaller: failed to parse store install JSON message");
        notify_webview_status(webview_weak, "error", "Malformed install request.");
        return;
    }

    const auto* obj = std::get_if<rfl::Object<rfl::Generic>>(&parsed->variant());
    if (!obj) {
        notify_webview_status(webview_weak, "error", "Invalid install request format.");
        return;
    }

    const std::string source = to_lower_ascii(get_json_string(*obj, "source"));
    const std::string name = get_json_string(*obj, "name");
    const std::string icon_url = sanitize_icon_url(get_json_string(*obj, "iconUrl"));

    if (source == "chrome") {
        const std::string ext_id = get_json_string(*obj, "id");
        if (!is_valid_chrome_id_strict(ext_id)) {
            orion::log_warning("StoreInstaller: rejected invalid Chrome extension ID: %s", ext_id.c_str());
            notify_webview_status(webview_weak, "error", "Invalid Chrome Web Store extension ID.");
            show_store_install_alert(
                win,
                _("Invalid Extension ID"),
                _("The Chrome Web Store extension identifier is invalid."));
            return;
        }

        const std::string crx_url = WebExtensions::chrome_webstore_crx_url(ext_id);
        StoreInstallMetadata meta{};
        meta.display_name = name;
        meta.icon_url = icon_url;
        meta.web_ext_id = ext_id;
        meta.type_hint = orion::ExtensionType::chrome;

        download_and_present_extension_package(win, webview, crx_url, std::move(meta));
        return;
    }

    if (source == "firefox") {
        const std::string slug = get_json_string(*obj, "slug");
        const std::string xpi_url = get_json_string(*obj, "xpiUrl");

        if (!slug.empty() && !is_valid_amo_slug_strict(slug)) {
            orion::log_warning("StoreInstaller: rejected invalid AMO slug: %s", slug.c_str());
            notify_webview_status(webview_weak, "error", "Invalid Firefox Add-on slug.");
            show_store_install_alert(
                win,
                _("Invalid Add-on Identifier"),
                _("The Firefox Add-ons identifier is invalid."));
            return;
        }

        StoreInstallMetadata meta{};
        meta.display_name = name;
        meta.icon_url = icon_url;
        if (!slug.empty()) {
            meta.gecko_id = "amo:" + slug;
        }
        meta.type_hint = orion::ExtensionType::firefox;

        if (!xpi_url.empty()) {
            if (!is_valid_amo_download_url(xpi_url)) {
                orion::log_warning("StoreInstaller: rejected disallowed AMO XPI URL: %s", xpi_url.c_str());
                notify_webview_status(webview_weak, "error", "Disallowed Mozilla Add-ons download URL.");
                show_store_install_alert(
                    win,
                    _("Blocked Add-on Download"),
                    _("Firefox Add-ons packages must be downloaded from Mozilla Add-ons over HTTPS."));
                return;
            }
            download_and_present_extension_package(win, webview, xpi_url, std::move(meta));
            return;
        }

        if (slug.empty()) {
            notify_webview_status(webview_weak, "error", "Missing Firefox Add-on identifier.");
            return;
        }

        fetch_amo_metadata_and_install(win, webview, slug, std::move(meta));
        return;
    }

    orion::log_warning("StoreInstaller: unknown extension store source '%s'", source.c_str());
    notify_webview_status(webview_weak, "error", "Unsupported extension store.");
}

void
install_extension_from_remote_url(
    MainWindow* win,
    WebKitWebView* webview,
    const std::string& url,
    const std::string& display_name,
    const std::string& icon_url,
    std::optional<orion::ExtensionType> type_hint)
{
    StoreInstallMetadata meta{};
    meta.display_name = display_name;
    meta.icon_url = sanitize_icon_url(icon_url);
    meta.type_hint = type_hint;

    download_and_present_extension_package(win, webview, url, std::move(meta));
}

} // namespace orion::gtk
