#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "yes_cancel_dialog.h"

struct _YesCancelDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(YesCancelDialog, yes_cancel_dialog, ADW_TYPE_DIALOG)

AdwDialog*
yes_cancel_dialog_new()
{
    return ADW_DIALOG(g_object_new(YES_CANCEL_DIALOG_TYPE, NULL));
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_yes_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
yes_cancel_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(yes_cancel_dialog_parent_class)->map(widget);
    YesCancelDialog* self = YES_CANCEL_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
yes_cancel_dialog_init(YesCancelDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* yes_btn = cirrus_button_new(_("Yes"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(yes_btn, 88, -1);
    g_signal_connect(yes_btn, "clicked", G_CALLBACK(on_yes_clicked), self);
    gtk_box_append(self->footer_box, yes_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Reset Erased Elements"), body, 380, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
yes_cancel_dialog_class_init(YesCancelDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = yes_cancel_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/yes_cancel_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, YesCancelDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, YesCancelDialog, footer_box);
}
