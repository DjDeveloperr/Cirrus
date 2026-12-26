#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "submit_non_secure_form_dialog.h"

struct _SubmitNonSecureFormDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(SubmitNonSecureFormDialog, submit_non_secure_form_dialog, ADW_TYPE_DIALOG)

AdwDialog*
submit_non_secure_form_dialog_new()
{
    return ADW_DIALOG(g_object_new(SUBMIT_NON_SECURE_FORM_DIALOG_TYPE, NULL));
}

static void
on_close_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("submit_non_secure_form: on_close_button_clicked()");
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_submit_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("submit_non_secure_form: on_submit_button_clicked()");
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
submit_non_secure_form_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(submit_non_secure_form_dialog_parent_class)->map(widget);
    SubmitNonSecureFormDialog* self = SUBMIT_NON_SECURE_FORM_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
submit_non_secure_form_dialog_init(SubmitNonSecureFormDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 92, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_close_button_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* submit_btn = cirrus_button_new(_("Submit"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_size_request(submit_btn, 96, -1);
    g_signal_connect(submit_btn, "clicked", G_CALLBACK(on_submit_button_clicked), self);
    gtk_box_append(self->footer_box, submit_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Submit Non-Secure Form"), body, 400, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
submit_non_secure_form_dialog_class_init(SubmitNonSecureFormDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = submit_non_secure_form_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/submit_non_secure_form_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, SubmitNonSecureFormDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, SubmitNonSecureFormDialog, footer_box);
}
