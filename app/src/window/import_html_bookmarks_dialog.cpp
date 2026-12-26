#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <format>
#include <common/src/log.h>
#include <util/text_util.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "import_html_bookmarks_dialog.h"

// TODO: Add Cancel button and cancellation support to core API and importer if needed

struct _ImportHtmlBookmarksDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* status_card_host;
    GtkBox* status_card_content;
    GtkBox* footer_box;

    GtkLabel* status_label;
    GtkLabel* result_label;
    CirrusButton* close_button;
};

G_DEFINE_TYPE(ImportHtmlBookmarksDialog, import_html_bookmarks_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child, int pad_v, int pad_h)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), pad_v, pad_h, pad_v, pad_h);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
on_dialog_map(GtkWidget* widget, gpointer)
{
    ImportHtmlBookmarksDialog* self = IMPORT_HTML_BOOKMARKS_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
import_html_bookmarks_dialog_new()
{
    return ADW_DIALOG(g_object_new(IMPORT_HTML_BOOKMARKS_DIALOG_TYPE, NULL));
}

void
import_html_bookmarks_dialog_set_result(ImportHtmlBookmarksDialog* self, int num_imported, orion::Error err)
{
    if (err) {
        gtk_label_set_label(self->status_label, _("Failed to import bookmarks"));
        gtk_widget_set_visible(GTK_WIDGET(self->result_label), FALSE);
    } else {
        gtk_label_set_label(self->status_label, _("Import complete:"));
        std::string s{};
        if (num_imported == 1) {
            s = orion::text::translatef("%1$d item imported", num_imported);
        } else {
            s = orion::text::translatef("%1$d items imported", num_imported);
        }
        std::string text = std::format("– {} ({})", _("Bookmarks"), s);
        gtk_label_set_label(self->result_label, text.c_str());
        gtk_widget_set_visible(GTK_WIDGET(self->result_label), TRUE);
    }

    // Unblock Close button
    gtk_widget_set_sensitive(GTK_WIDGET(self->close_button), TRUE);

    // Enable closing the dialog
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);
}

static void
on_close_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
import_html_bookmarks_dialog_init(ImportHtmlBookmarksDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->status_card_host, GTK_WIDGET(self->status_card_content), 12, 14);

    GtkWidget* close_btn = cirrus_button_new(_("Close"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(close_btn, 88, -1);
    gtk_widget_set_sensitive(close_btn, FALSE); // enabled when the result is ready
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), self);
    gtk_box_append(self->footer_box, close_btn);
    self->close_button = CIRRUS_BUTTON(close_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Import Bookmarks"), body, 440, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
import_html_bookmarks_dialog_class_init(ImportHtmlBookmarksDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/import_html_bookmarks_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ImportHtmlBookmarksDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ImportHtmlBookmarksDialog, status_card_host);
    gtk_widget_class_bind_template_child(widget_class, ImportHtmlBookmarksDialog, status_card_content);
    gtk_widget_class_bind_template_child(widget_class, ImportHtmlBookmarksDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, ImportHtmlBookmarksDialog, status_label);
    gtk_widget_class_bind_template_child(widget_class, ImportHtmlBookmarksDialog, result_label);
}
