#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "software_update_dialog.h"
#include "updating_orion_dialog.h"
#include "util/dialog_util.h"

struct _SoftwareUpdateDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* notes_card_host;
    GtkBox* notes_card_content;
    GtkBox* options_card_host;
    GtkBox* options_card_content;
    GtkBox* footer_box;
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

AdwDialog*
software_update_dialog_new()
{
    return ADW_DIALOG(g_object_new(SOFTWARE_UPDATE_DIALOG_TYPE, NULL));
}

static void
on_skip_version_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_install_update_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_info("software_update: on_install_update_clicked()");

    GtkWindow* parent_window = orion::gtk::get_parent_window(GTK_WIDGET(user_data));
    adw_dialog_close(ADW_DIALOG(user_data));

    adw_dialog_present(updating_orion_dialog_new(), GTK_WIDGET(parent_window));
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

    wrap_in_section_card(self->notes_card_host, GTK_WIDGET(self->notes_card_content), 12);
    wrap_in_section_card(self->options_card_host, GTK_WIDGET(self->options_card_content), 10);

    GtkWidget* skip_btn = cirrus_button_new(_("Skip This Version"), CK_BUTTON_SECONDARY);
    g_signal_connect(skip_btn, "clicked", G_CALLBACK(on_skip_version_clicked), self);
    gtk_box_append(self->footer_box, skip_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(self->footer_box, spacer);

    GtkWidget* install_btn = cirrus_button_new(_("Install Update"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(install_btn, 124, -1);
    g_signal_connect(install_btn, "clicked", G_CALLBACK(on_install_update_clicked), self);
    gtk_box_append(self->footer_box, install_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Software Update"), body, 460, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
software_update_dialog_class_init(SoftwareUpdateDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = software_update_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/software_update_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, notes_card_host);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, notes_card_content);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, options_card_host);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, options_card_content);
    gtk_widget_class_bind_template_child(widget_class, SoftwareUpdateDialog, footer_box);
}
