#pragma once

#include <core/dto/extension_dto.h>

#include <optional>
#include <string>

#include "window/main_window/main_window.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#else
struct _WebKitWebView;
typedef struct _WebKitWebView WebKitWebView;
#endif

namespace orion::gtk {

inline constexpr const char* kStoreInstallScriptWorld = "orion-store-install-world";
inline constexpr const char* kStoreInstallMessageHandler = "orionStoreInstall";

// Returns true when `url` has a `.crx` or `.xpi` path (ignoring query/fragment)
// or `mime_type` is `application/x-chrome-extension` or `application/x-xpinstall`.
bool is_extension_package_url_or_mime(const std::string& url, const std::string& mime_type);

// Handles a JSON install request posted by `store_install_scripts` from Chrome Web Store
// or Firefox Add-ons (AMO), validates all identifiers/URLs strictly, and initiates
// asynchronous download, package inspection, and AddWebExtensionDialog presentation.
void handle_store_install_message(
    MainWindow* win,
    WebKitWebView* webview,
    const std::string& json_payload);

// Downloads an extension package from a validated remote URL into the secure
// user cache directory (`g_get_user_cache_dir()/cirrus/ext-downloads/`), verifies
// it with `WebExtensions::inspect_extension_package()`, and opens
// `AddWebExtensionDialog` on `win`.
void install_extension_from_remote_url(
    MainWindow* win,
    WebKitWebView* webview,
    const std::string& url,
    const std::string& display_name,
    const std::string& icon_url,
    std::optional<orion::ExtensionType> type_hint);

} // namespace orion::gtk
