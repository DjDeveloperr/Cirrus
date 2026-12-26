#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "error_url_dialog.h"

struct _ErrorUrlDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(ErrorUrlDialog, error_url_dialog, ADW_TYPE_DIALOG)

AdwDialog*
error_url_dialog_new()
{
    return ADW_DIALOG(g_object_new(ERROR_URL_DIALOG_TYPE, NULL));
}

static void
on_ok_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
error_url_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(error_url_dialog_parent_class)->map(widget);
    ErrorUrlDialog* self = ERROR_URL_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
error_url_dialog_init(ErrorUrlDialog* self)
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
    self->chrome_card = cirrus_sheet_chrome_new(_("Invalid URL"), body, 380, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
error_url_dialog_class_init(ErrorUrlDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = error_url_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/error_url_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ErrorUrlDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ErrorUrlDialog, footer_box);
}
