#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <common/src/defer.h>

#include "certificate_error_page_helper.h"
#include "orion_webkit_webview.h"
#include "window/main_window/main_window.h"
#include <adwaita.h>
#include "util/html_injector.h"
#include "util/text_util.h"
#include "util/file_util.h"
#include "error_page_helper.h"

CertificateErrorPageBuilder::CertificateErrorPageBuilder(WebKitWebView* web_view)
    : web_view(web_view)
{
}

CertificateErrorPageBuilder&
CertificateErrorPageBuilder::set_url(std::string url)
{
    this->url = std::move(url);
    return *this;
}

CertificateErrorPageBuilder&
CertificateErrorPageBuilder::set_warning(std::string warning)
{
    this->warning = std::move(warning);
    return *this;
}

CertificateErrorPageBuilder&
CertificateErrorPageBuilder::allow_bypass(bool allowed)
{
    this->can_skip = allowed;
    return *this;
}

void
CertificateErrorPageBuilder::load()
{
    gchar* html = orion::load_text_from_resource(GRESOURCE_PREFIX "/internalHTML/certificate_error.html");
    defer([html] { g_free(html); });

    std::string button_text;
    if (can_skip) {
        std::string first = R"verbatim(<a class="accent-button" href="javascript:CertificateWarningHandler.skipCertificateWarning()"><div>)verbatim";
        std::string second = R"(</div></a>)";
        button_text = orion::text::translatef("%1$s Visit Insecure %2$s", first.c_str(), second.c_str());
    }

    // HTML-escape all dynamic warning/title text before injection, then expand ONLY
    // the trusted internal control-byte markers (which cannot originate from user input
    // because '&' was escaped and control bytes are stripped from URLs before formatting).
    std::string safe_warning = orion::text::escape_html_text(warning);
    auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all(safe_warning, "&#x1e;", "<br /><br />");
    replace_all(safe_warning, "&#x1f;", "<a href='javascript:CertificateWarningHandler.showCertificate()' role='button'>");
    replace_all(safe_warning, "&#x1d;", "</a>.");

    bool is_dark = false;
    if (AdwStyleManager* style_mgr = adw_style_manager_get_default();
        style_mgr && adw_style_manager_get_dark(style_mgr)) {
        is_dark = true;
    } else if (GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(web_view));
               root && GTK_IS_WIDGET(root) &&
               gtk_widget_has_css_class(GTK_WIDGET(root), "orion-dark")) {
        is_dark = true;
    }

    orion::HtmlInjector injector;
    injector.set("TitleText", orion::text::escape_html_text(_("This connection is not private")))
            .set("WarningText", safe_warning)
            .set("SkipButton", button_text)
            .set("Theme", is_dark ? "dark" : "light")
            .set("ThemeColor", is_dark ? "#141416" : "#f6f6f7");

    const GdkRGBA bg = is_dark
        ? GdkRGBA{20.0f / 255.0f, 20.0f / 255.0f, 22.0f / 255.0f, 1.0f}
        : GdkRGBA{246.0f / 255.0f, 246.0f / 255.0f, 247.0f / 255.0f, 1.0f};
    if (ORION_IS_WEBKIT_WEBVIEW(web_view)) {
        orion_webkit_webview_prepare_internal_error_page(ORION_WEBKIT_WEBVIEW(web_view), &bg);
    }

    std::string result = injector.process(html);
    g_object_set_data(G_OBJECT(web_view), "orion-tls-error-page-pending", GINT_TO_POINTER(1));
    webkit_web_view_load_alternate_html(
        web_view,
        result.c_str(),
        url.c_str(), // content_uri (displayed in address bar)
        "about:blank"); // base_uri: isolate error page origin from failing site
}
#endif