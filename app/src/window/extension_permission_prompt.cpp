#include "window/extension_permission_prompt.h"

#include "util/text_util.h"

#include <adwaita.h>
#include <glib/gi18n.h>

#include <algorithm>
#include <utility>

namespace orion::gtk {
namespace {

struct PromptState {
    std::function<void(bool)> on_decision;
    bool decided = false;

    void decide(bool granted)
    {
        if (decided) {
            return;
        }
        decided = true;
        auto cb = std::move(on_decision);
        if (cb) {
            cb(granted);
        }
    }
};

std::string
describe_permission(const std::string& permission)
{
    if (permission == "<all_urls>" || permission == "*://*/*" ||
        permission == "http://*/*" || permission == "https://*/*") {
        return _("Read and change your data on all websites");
    }
    if (permission.find("://") != std::string::npos) {
        return orion::text::translatef(_("Read and change data on %1$s"), permission.c_str());
    }
    if (permission == "tabs" || permission == "activeTab") {
        return _("Read your browser tabs and active page");
    }
    if (permission == "storage" || permission == "unlimitedStorage") {
        return _("Store extension data locally");
    }
    if (permission == "cookies") {
        return _("Read and modify cookies");
    }
    if (permission == "history") {
        return _("Read your browsing history");
    }
    if (permission == "bookmarks") {
        return _("Read and modify your bookmarks");
    }
    if (permission == "notifications") {
        return _("Display notifications");
    }
    if (permission == "contextMenus") {
        return _("Add items to the right-click context menu");
    }
    if (permission == "webRequest" || permission == "webRequestBlocking" ||
        permission == "declarativeNetRequest" ||
        permission == "declarativeNetRequestWithHostAccess") {
        return _("Inspect or block network requests");
    }
    if (permission == "scripting") {
        return _("Inject scripts and styles into websites");
    }
    if (permission == "clipboardRead" || permission == "clipboardWrite") {
        return _("Read or write clipboard contents");
    }
    if (permission == "alarms") {
        return _("Schedule background tasks");
    }
    if (permission == "downloads") {
        return _("Manage your downloads");
    }
    if (permission == "geolocation") {
        return _("Access your physical location");
    }
    if (permission == "management") {
        return _("Manage your installed extensions");
    }
    if (permission == "nativeMessaging") {
        return _("Communicate with cooperating native applications");
    }
    if (permission == "privacy") {
        return _("Change your privacy-related settings");
    }
    if (permission == "proxy") {
        return _("Control your browser proxy settings");
    }
    if (permission == "topSites") {
        return _("Read a list of your most frequently visited websites");
    }
    if (permission == "webNavigation") {
        return _("Monitor browser navigation activity");
    }
    if (permission == "browsingData") {
        return _("Clear browsing history, cookies, and cached data");
    }
    if (permission == "sessions") {
        return _("Access recently closed tabs and sessions");
    }
    if (permission == "sidePanel") {
        return _("Display content in the browser sidebar");
    }
    if (permission == "tabGroups") {
        return _("View and manage your tab groups");
    }
    if (permission == "debugger") {
        return _("Access the page debugger backend");
    }
    return permission;
}

std::string
describe_origin(const std::string& origin)
{
    if (origin == "<all_urls>" || origin == "*://*/*" ||
        origin == "http://*/*" || origin == "https://*/*") {
        return _("Read and change your data on all websites");
    }
    return orion::text::translatef(_("Read and change data on %1$s"), origin.c_str());
}

void
append_unique(std::vector<std::string>& out, std::string value)
{
    if (value.empty()) {
        return;
    }
    if (std::find(out.begin(), out.end(), value) == out.end()) {
        out.push_back(std::move(value));
    }
}

GtkWidget*
make_bullet_label(const std::string& text)
{
    const std::string line = "• " + text;
    GtkWidget* label = gtk_label_new(line.c_str());
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 46);
    return label;
}

GtkWidget*
make_section_heading(const char* text)
{
    GtkWidget* label = gtk_label_new(text);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_widget_add_css_class(label, "caption-heading");
    gtk_widget_add_css_class(label, "dim-label");
    return label;
}

void
on_alert_response(AdwAlertDialog*, const char* response, gpointer user_data)
{
    auto* state = static_cast<PromptState*>(user_data);
    if (!state) {
        return;
    }
    state->decide(g_strcmp0(response, "allow") == 0);
}

void
on_prompt_state_destroy(gpointer user_data, GClosure*)
{
    auto* state = static_cast<PromptState*>(user_data);
    if (!state) {
        return;
    }
    state->decide(false);
    delete state;
}

} // namespace

void
show_extension_permission_prompt(
    GtkWidget* parent,
    const std::string& extension_name,
    const std::vector<std::string>& permissions,
    const std::vector<std::string>& origins,
    std::function<void(bool granted)> on_decision)
{
    if (!parent) {
        if (on_decision) {
            on_decision(false);
        }
        return;
    }

    const std::string display_name = extension_name.empty()
        ? std::string(_("This extension"))
        : extension_name;
    const std::string heading = orion::text::translatef(
        _("Allow “%1$s” additional permissions?"),
        display_name.c_str());

    AdwDialog* dialog = adw_alert_dialog_new(
        heading.c_str(),
        _("This extension is requesting the following additional access:"));

    std::vector<std::string> permission_items;
    for (const std::string& perm : permissions) {
        append_unique(permission_items, describe_permission(perm));
    }

    std::vector<std::string> origin_items;
    for (const std::string& origin : origins) {
        std::string desc = describe_origin(origin);
        if (std::find(permission_items.begin(), permission_items.end(), desc) == permission_items.end()) {
            append_unique(origin_items, std::move(desc));
        }
    }

    GtkWidget* list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(list_box, TRUE);
    gtk_widget_set_margin_top(list_box, 4);
    gtk_widget_set_margin_bottom(list_box, 4);
    gtk_widget_set_margin_start(list_box, 4);
    gtk_widget_set_margin_end(list_box, 4);

    if (permission_items.empty() && origin_items.empty()) {
        gtk_box_append(
            GTK_BOX(list_box),
            make_bullet_label(_("Additional extension access requested.")));
    } else {
        const bool show_section_headers = !permission_items.empty() && !origin_items.empty();
        if (!permission_items.empty()) {
            if (show_section_headers) {
                gtk_box_append(GTK_BOX(list_box), make_section_heading(_("Permissions")));
            }
            for (const std::string& desc : permission_items) {
                gtk_box_append(GTK_BOX(list_box), make_bullet_label(desc));
            }
        }
        if (!origin_items.empty()) {
            if (show_section_headers) {
                GtkWidget* header = make_section_heading(_("Websites"));
                gtk_widget_set_margin_top(header, 6);
                gtk_box_append(GTK_BOX(list_box), header);
            }
            for (const std::string& desc : origin_items) {
                gtk_box_append(GTK_BOX(list_box), make_bullet_label(desc));
            }
        }
    }

    const size_t total_items = permission_items.size() + origin_items.size();
    if (total_items > 6) {
        GtkWidget* scrolled = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(
            GTK_SCROLLED_WINDOW(scrolled),
            GTK_POLICY_NEVER,
            GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 240);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list_box);
        adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), scrolled);
    } else {
        adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), list_box);
    }

    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "deny", _("_Deny"));
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "allow", _("_Allow"));
    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dialog), "allow", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "allow");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "deny");

    auto* state = new PromptState{
        .on_decision = std::move(on_decision),
        .decided = false,
    };

    g_signal_connect_data(
        dialog,
        "response",
        G_CALLBACK(on_alert_response),
        state,
        on_prompt_state_destroy,
        G_CONNECT_DEFAULT);

    adw_dialog_present(dialog, parent);
}

} // namespace orion::gtk
