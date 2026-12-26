#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "import_from_extension_dialog.h"
#include "util/dialog_util.h"

struct _ImportFromExtensionDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* step1_card_host;
    GtkBox* step1_card_content;
    GtkBox* step2_card_host;
    GtkBox* step2_card_content;
    GtkBox* import_file_btn_host;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(ImportFromExtensionDialog, import_from_extension_dialog, ADW_TYPE_DIALOG)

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
    ImportFromExtensionDialog* self = IMPORT_FROM_EXTENSION_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
import_from_extension_dialog_new()
{
    return ADW_DIALOG(g_object_new(IMPORT_FROM_EXTENSION_DIALOG_TYPE, NULL));
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_import_csv_file_clicked(CirrusButton*, gpointer user_data)
{
    auto file_dialog = gtk_file_dialog_new();
    gtk_file_dialog_open(file_dialog, orion::gtk::get_parent_window(GTK_WIDGET(user_data)), NULL, NULL, NULL);
    g_object_unref(file_dialog);
}

static void
import_from_extension_dialog_init(ImportFromExtensionDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->step1_card_host, GTK_WIDGET(self->step1_card_content), 12, 14);
    wrap_in_section_card(self->step2_card_host, GTK_WIDGET(self->step2_card_content), 12, 14);

    GtkWidget* import_csv_btn = cirrus_button_new(_("Import 1Password CSV File…"), CK_BUTTON_PRIMARY);
    g_signal_connect(import_csv_btn, "clicked", G_CALLBACK(on_import_csv_file_clicked), self);
    gtk_box_append(self->import_file_btn_host, import_csv_btn);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Import from Password Manager"), body, 500, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
import_from_extension_dialog_class_init(ImportFromExtensionDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/import_from_extension_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, step1_card_host);
    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, step1_card_content);
    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, step2_card_host);
    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, step2_card_content);
    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, import_file_btn_host);
    gtk_widget_class_bind_template_child(widget_class, ImportFromExtensionDialog, footer_box);
}
