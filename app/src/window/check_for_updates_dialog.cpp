#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <libsoup/soup.h>
#include <string>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "check_for_updates_dialog.h"
#include "software_update_dialog.h"
#include "util/dialog_util.h"
#include "util/update_check.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"

struct _CheckForUpdatesDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkLabel* headline_label;
    GtkLabel* status_label;
    GtkBox* progress_card_host;
    GtkBox* progress_card_content;
    GtkBox* footer_box;

    GtkProgressBar* progress_bar;
    guint progress_timer_id;

    SoupSession* soup_session;
    GCancellable* cancellable;
};

G_DEFINE_TYPE(CheckForUpdatesDialog, check_for_updates_dialog, ADW_TYPE_DIALOG)

static void start_update_check(CheckForUpdatesDialog* self);

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 12, 14, 12, 14);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
clear_footer(GtkBox* footer)
{
    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(footer))) {
        gtk_box_remove(footer, child);
    }
}

static void
stop_progress_timer(CheckForUpdatesDialog* self)
{
    if (self->progress_timer_id != 0) {
        g_source_remove(self->progress_timer_id);
        self->progress_timer_id = 0;
    }
}

AdwDialog*
check_for_updates_dialog_new()
{
    AdwDialog* dialog = ADW_DIALOG(g_object_new(CHECK_FOR_UPDATES_DIALOG_TYPE, NULL));
    orion::log_debug("check_for_updates: %p", static_cast<void*>(dialog));
    return dialog;
}

static gboolean
on_progress_bar_timer(CheckForUpdatesDialog* self)
{
    gtk_progress_bar_pulse(self->progress_bar);
    return G_SOURCE_CONTINUE;
}

static void
on_close_clicked(CirrusButton*, gpointer user_data)
{
    CheckForUpdatesDialog* self = CHECK_FOR_UPDATES_DIALOG(user_data);
    if (self->cancellable) {
        g_cancellable_cancel(self->cancellable);
    }
    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_view_releases_clicked(CirrusButton*, gpointer user_data)
{
    CheckForUpdatesDialog* self = CHECK_FOR_UPDATES_DIALOG(user_data);
    GtkWindow* parent_window = orion::gtk::get_parent_window(GTK_WIDGET(self));
    if (parent_window && MAIN_IS_WINDOW(parent_window)) {
        if (OrionWebviewTabView* view = main_window_get_webview_tab_view(MAIN_WINDOW(parent_window))) {
            orion_webview_tab_view_new_tab_with_uri(view, cirrus::update_check::kGithubReleasesPageUrl);
        }
    }
    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_retry_clicked(CirrusButton*, gpointer user_data)
{
    start_update_check(CHECK_FOR_UPDATES_DIALOG(user_data));
}

static void
show_up_to_date_state(CheckForUpdatesDialog* self, const std::string& latest_ver)
{
    stop_progress_timer(self);
    gtk_widget_set_visible(GTK_WIDGET(self->progress_bar), FALSE);
    gtk_label_set_text(self->headline_label, _("Cirrus is Up to Date"));

    std::string msg = "Cirrus " + std::string(APPLICATION_VERSION) +
        " is currently the latest available release";
    if (!latest_ver.empty() && latest_ver != APPLICATION_VERSION) {
        msg += " (latest published: " + latest_ver + ")";
    }
    msg += ".";
    gtk_label_set_text(self->status_label, msg.c_str());

    clear_footer(self->footer_box);
    GtkWidget* releases_btn = cirrus_button_new(_("View Releases"), CK_BUTTON_SECONDARY);
    g_signal_connect(releases_btn, "clicked", G_CALLBACK(on_view_releases_clicked), self);
    gtk_box_append(self->footer_box, releases_btn);

    GtkWidget* done_btn = cirrus_button_new(_("Done"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(done_btn, 92, -1);
    g_signal_connect(done_btn, "clicked", G_CALLBACK(on_close_clicked), self);
    gtk_box_append(self->footer_box, done_btn);
}

static void
show_error_state(CheckForUpdatesDialog* self, const std::string& detail)
{
    stop_progress_timer(self);
    gtk_widget_set_visible(GTK_WIDGET(self->progress_bar), FALSE);
    gtk_label_set_text(self->headline_label, _("Couldn\xE2\x80\x99t Check for Updates"));

    std::string msg = "Unable to reach GitHub Releases";
    if (!detail.empty()) {
        msg += ": " + detail;
    }
    msg += ".";
    gtk_label_set_text(self->status_label, msg.c_str());

    clear_footer(self->footer_box);
    GtkWidget* close_btn = cirrus_button_new(_("Close"), CK_BUTTON_SECONDARY);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), self);
    gtk_box_append(self->footer_box, close_btn);

    GtkWidget* retry_btn = cirrus_button_new(_("Retry"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(retry_btn, 92, -1);
    g_signal_connect(retry_btn, "clicked", G_CALLBACK(on_retry_clicked), self);
    gtk_box_append(self->footer_box, retry_btn);
}

static void
on_releases_response(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    GError* error = nullptr;
    GBytes* bytes = soup_session_send_and_read_finish(SOUP_SESSION(source_object), res, &error);
    if (error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_error_free(error);
        return;
    }

    CheckForUpdatesDialog* self = CHECK_FOR_UPDATES_DIALOG(user_data);
    if (error || !bytes) {
        std::string msg = error && error->message ? error->message : "network error";
        if (error) {
            g_error_free(error);
        }
        orion::log_warning("check_for_updates: request failed: %s", msg.c_str());
        show_error_state(self, msg);
        return;
    }

    gsize len = 0;
    const char* raw = static_cast<const char*>(g_bytes_get_data(bytes, &len));
    std::string_view payload(raw ? raw : "", len);

    // Include pre-releases while running 0.x / beta builds so early adopters receive updates.
    constexpr bool kIncludePrereleases =
#if defined(APPLICATION_IS_BETA) && APPLICATION_IS_BETA
        true;
#else
        (APPLICATION_VERSION[0] == '0');
#endif

    const auto latest = cirrus::update_check::parse_latest_github_release(payload, kIncludePrereleases);
    g_bytes_unref(bytes);

    if (!latest.has_value()) {
        show_up_to_date_state(self, "");
        return;
    }

    if (cirrus::update_check::is_newer_version(APPLICATION_VERSION, latest->tag_name)) {
        stop_progress_timer(self);
#if defined(FLATPAK_BUILD) && FLATPAK_BUILD
        constexpr bool kPreferFlatpak = true;
#else
        constexpr bool kPreferFlatpak = false;
#endif
        const std::string download_url = cirrus::update_check::select_best_download_url(
            *latest, cirrus::update_check::current_arch_name(), kPreferFlatpak);
        GtkWindow* parent_window = orion::gtk::get_parent_window(GTK_WIDGET(self));
        adw_dialog_close(ADW_DIALOG(self));
        if (parent_window) {
            adw_dialog_present(
                software_update_dialog_new_for_release(*latest, download_url),
                GTK_WIDGET(parent_window));
        }
        return;
    }

    show_up_to_date_state(self, latest->version);
}

static void
start_update_check(CheckForUpdatesDialog* self)
{
    if (self->cancellable) {
        g_cancellable_cancel(self->cancellable);
        g_clear_object(&self->cancellable);
    }
    self->cancellable = g_cancellable_new();

    gtk_label_set_text(self->headline_label, _("Checking for Updates\xE2\x80\xA6"));
    gtk_label_set_text(self->status_label, _("Checking GitHub Releases for Cirrus updates\xE2\x80\xA6"));
    gtk_widget_set_visible(GTK_WIDGET(self->progress_bar), TRUE);

    clear_footer(self->footer_box);
    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 96, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_close_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    stop_progress_timer(self);
    self->progress_timer_id = g_timeout_add(100, G_SOURCE_FUNC(on_progress_bar_timer), self);

    if (!self->soup_session) {
        self->soup_session = soup_session_new();
        soup_session_set_timeout(self->soup_session, 10);
        soup_session_set_user_agent(self->soup_session, "Cirrus/" APPLICATION_VERSION);
    }

    SoupMessage* msg = soup_message_new("GET", cirrus::update_check::kGithubReleasesApiUrl);
    if (!msg) {
        show_error_state(self, "invalid release endpoint");
        return;
    }
    SoupMessageHeaders* headers = soup_message_get_request_headers(msg);
    soup_message_headers_append(headers, "Accept", "application/vnd.github+json");
    soup_message_headers_append(headers, "X-GitHub-Api-Version", "2022-11-28");

    soup_session_send_and_read_async(
        self->soup_session,
        msg,
        G_PRIORITY_DEFAULT,
        self->cancellable,
        on_releases_response,
        self);
    g_object_unref(msg);
}

static void
check_for_updates_dialog_dispose(GObject* obj)
{
    CheckForUpdatesDialog* self = CHECK_FOR_UPDATES_DIALOG(obj);
    stop_progress_timer(self);
    if (self->cancellable) {
        g_cancellable_cancel(self->cancellable);
        g_clear_object(&self->cancellable);
    }
    g_clear_object(&self->soup_session);
    G_OBJECT_CLASS(check_for_updates_dialog_parent_class)->dispose(obj);
}

static void
check_for_updates_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(check_for_updates_dialog_parent_class)->map(widget);
    CheckForUpdatesDialog* self = CHECK_FOR_UPDATES_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
check_for_updates_dialog_init(CheckForUpdatesDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->progress_card_host, GTK_WIDGET(self->progress_card_content));

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Check for Updates"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    start_update_check(self);
}

static void
check_for_updates_dialog_class_init(CheckForUpdatesDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = check_for_updates_dialog_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = check_for_updates_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/check_for_updates_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, headline_label);
    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, status_label);
    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, progress_card_host);
    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, progress_card_content);
    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, CheckForUpdatesDialog, progress_bar);
}
