#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "invalid_setup_key_dialog.h"

struct _InvalidSetupKeyDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(InvalidSetupKeyDialog, invalid_setup_key_dialog, ADW_TYPE_DIALOG)

AdwDialog*
invalid_setup_key_dialog_new()
{
    return ADW_DIALOG(g_object_new(INVALID_SETUP_KEY_DIALOG_TYPE, NULL));
}

static void
on_ok_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
invalid_setup_key_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(invalid_setup_key_dialog_parent_class)->map(widget);
    InvalidSetupKeyDialog* self = INVALID_SETUP_KEY_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
invalid_setup_key_dialog_init(InvalidSetupKeyDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* ok_btn = cirrus_button_new(_("OK"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(ok_btn, 96, -1);
    g_signal_connect(ok_btn, "clicked", G_CALLBACK(on_ok_clicked), self);
    gtk_box_append(self->footer_box, ok_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Invalid Setup Key"), body, 380, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
invalid_setup_key_dialog_class_init(InvalidSetupKeyDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = invalid_setup_key_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/invalid_setup_key_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, InvalidSetupKeyDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, InvalidSetupKeyDialog, footer_box);
}
