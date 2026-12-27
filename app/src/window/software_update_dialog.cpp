#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <string>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "software_update_dialog.h"
#include "util/dialog_util.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"

struct _SoftwareUpdateDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkLabel* title_label;
    GtkLabel* subtitle_label;
    GtkBox* notes_card_host;
    GtkBox* notes_card_content;
    GtkLabel* notes_label;
    GtkBox* footer_box;

    char* download_url;
    char* release_page_url;
};

G_DEFINE_TYPE(SoftwareUpdateDialog, software_update_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child, int pad_v)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), pad_v, 14, pad_v, 14);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
open_url_in_parent_window(GtkWidget* widget, const char* url)
{
    if (!url || !*url) {
        return;
    }
    GtkWindow* parent_window = orion::gtk::get_parent_window(widget);
    if (parent_window && MAIN_IS_WINDOW(parent_window)) {
        OrionWebviewTabView* view = main_window_get_webview_tab_view(MAIN_WINDOW(parent_window));
        if (view) {
            orion_webview_tab_view_new_tab_with_uri(view, url);
            return;
        }
    }
    GtkUriLauncher* launcher = gtk_uri_launcher_new(url);
    gtk_uri_launcher_launch(launcher, parent_window, nullptr, nullptr, nullptr);
    g_object_unref(launcher);
}

AdwDialog*
software_update_dialog_new()
{
    return ADW_DIALOG(g_object_new(SOFTWARE_UPDATE_DIALOG_TYPE, NULL));
}

AdwDialog*
software_update_dialog_new_for_release(
    const cirrus::update_check::ReleaseInfo& release,
    const std::string& download_url)
{
    SoftwareUpdateDialog* self = SOFTWARE_UPDATE_DIALOG(g_object_new(SOFTWARE_UPDATE_DIALOG_TYPE, NULL));

    const std::string display_ver = release.version.empty() ? release.tag_name : release.version;
    std::string title = "Cirrus " + display_ver + " is available!";
    if (release.prerelease) {
        title = "Cirrus " + display_ver + " (Pre-Release) is available!";
    }
    gtk_label_set_text(self->title_label, title.c_str());

    const std::string subtitle =
        "Cirrus " + display_ver + " is now available \xE2\x80\x94 you have " +
        std::string(APPLICATION_VERSION) + ". Would you like to download it now?";
    gtk_label_set_text(self->subtitle_label, subtitle.c_str());

    if (!release.body.empty()) {
        gtk_label_set_text(self->notes_label, release.body.c_str());
    }

    g_free(self->download_url);
    self->download_url = g_strdup(download_url.empty()
        ? cirrus::update_check::kGithubReleasesPageUrl
        : download_url.c_str());

    g_free(self->release_page_url);
    self->release_page_url = g_strdup(release.html_url.empty()
        ? cirrus::update_check::kGithubReleasesPageUrl
        : release.html_url.c_str());

    return ADW_DIALOG(self);
}

static void
on_later_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_release_page_clicked(CirrusButton*, gpointer user_data)
{
    SoftwareUpdateDialog* self = SOFTWARE_UPDATE_DIALOG(user_data);
    const char* url = self->release_page_url ? self->release_page_url : cirrus::update_check::kGithubReleasesPageUrl;
    open_url_in_parent_window(GTK_WIDGET(self), url);
    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_download_update_clicked(CirrusButton*, gpointer user_data)
{
    SoftwareUpdateDialog* self = SOFTWARE_UPDATE_DIALOG(user_data);
    const char* url = self->download_url ? self->download_url : cirrus::update_check::kGithubReleasesPageUrl;
    orion::log_info("software_update: opening download URL %s", url);
    open_url_in_parent_window(GTK_WIDGET(self), url);
    adw_dialog_close(ADW_DIALOG(self));
}

static void
software_update_dialog_finalize(GObject* obj)
{
    SoftwareUpdateDialog* self = SOFTWARE_UPDATE_DIALOG(obj);
    g_clear_pointer(&self->download_url, g_free);
    g_clear_pointer(&self->release_page_url, g_free);
    G_OBJECT_CLASS(software_update_dialog_parent_class)->finalize(obj);
}

static void
software_update_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(software_update_dialog_parent_class)->map(widget);
    SoftwareUpdateDialog* self = SOFTWARE_UPDATE_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
software_update_dialog_init(SoftwareUpdateDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    self->download_url = g_strdup(cirrus::update_check::kGithubReleasesPageUrl);
    self->release_page_url = g_strdup(cirrus::update_check::kGithubReleasesPageUrl);

    wrap_in_section_card(self->notes_card_host, GTK_WIDGET(self->notes_card_content), 12);

    GtkWidget* later_btn = cirrus_button_new(_("Later"), CK_BUTTON_SECONDARY);
    g_signal_connect(later_btn, "clicked", G_CALLBACK(on_later_clicked), self);
    gtk_box_append(self->footer_box, later_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(self->footer_box, spacer);

    GtkWidget* page_btn = cirrus_button_new(_("Release Page"), CK_BUTTON_SECONDARY);
    g_signal_connect(page_btn, "clicked", G_CALLBACK(on_release_page_clicked), self);
    gtk_box_append(self->footer_box, page_btn);

    GtkWidget* download_btn = cirrus_button_new(_("Download Update"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(download_btn, 136, -1);
    g_signal_connect(download_btn, "clicked", G_CALLBACK(on_download_update_clicked), self);
    gtk_box_append(self->footer_box, download_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Software Update"), body, 480, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
software_update_dialog_class_init(SoftwareUpdateDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = software_update_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = software_update_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/software_update_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, title_label);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, subtitle_label);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, notes_card_host);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, notes_card_content);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, notes_label);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, footer_box);
}
